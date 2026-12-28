# Measurements

The figures behind the design in [AGENTS.md](../AGENTS.md): what was measured, where (host, emulator, board), on what, and what
was tried and dropped. Sections follow the parts of AGENTS.md. A figure that is not measured is marked ASSUMED. Newer
measurements go under the heading of the part they measure, with the date when it matters.

## Network and rooms

### Rooms across networks, on the boards

Checked on the boards: B behind the home router (192.168.1.x), A and a Mac behind a second router under it (192.168.2.x, A seen as
a symmetric NAT); B did not advertise its local address until the lwIP fix (P4 section), and the home router does not loop back to
its public address; after it A's guitar reached B, 750 packets/s, 0 lost. Not tested: two members in different homes (only the
hole punching then), a symmetric NAT on both sides (no relay fallback).

### IPv4 and IPv6 between Paris and Nantes

A MacBook on Wi-Fi in Paris (Bouygues Bbox, a UniFi router behind it, IPv6 through a NAT66 rule on the UniFi: the
Bbox delegates a prefix but does not route it back) and the Ubuntu server in Nantes (Orange Livebox), UDP echoes 20 ms apart
on both families at once, 3000 per family, none lost (`rtt46.py`, not in the repository). Round trip measured from Paris: IPv4
min 10.35, median 12.60, p90 14.79, p99 22.88 ms; IPv6 min 8.94, median 10.94, p90 13.08, p99 21.36 ms: IPv6 1.4 to 1.7 ms
shorter at every percentile (from Nantes: median 12.41 against 11.27). Wi-Fi adds about 2 ms to both (the board on its cable
measured 8.2 ms over IPv4). The Livebox drops an IPv6 datagram from Paris until Nantes has sent to that address (a probe from
Paris alone: none of 40 arrived), so both ends must know each other's public address. Why the member paths
(`PathSelector`) exist; the path chosen in a room is not measured yet.

### Clock drift

Clock drift (`clock_sync.hpp`, `ClockSync`, `NodeConfig::clockSync`, on by default): AoO compensates drift between two sample
clocks by resampling, but only from the stamps it is given, and every node stamps with a clock from the same quartz as its audio
(the P4: `esp_timer`), so each alone saw 0 ppm. Measured between the P4 in Paris and a Linux node in Nantes (one endurance
session, on a temporary branch): about 30 ppm, the jitter buffer fill sliding 4.6 ms in 140 s, an underrun and a
stream reset every 2-3 min one way. The relayed clock: every node pings (datagrams "JZCLK", 31 bytes, 20 per second per peer,
never handed to AoO) the nodes whose AoO packets it hears and those that ping it, takes each second the offset of the shortest
round trip to the reference (the smallest instance heard: the discovery instance, else random), fits a line through the last 128
(`ReferenceFit`; with 5 pings per second and 64 s the rate it followed wandered 13 to 44 ppm where the probes of the endurance
session saw 25 to 36, and the buffer drifted into an underrun; with 20 and 128 s, 23 to 35 and no underrun past the start in 5
min) and stamps AoO at the reference's rate: only the rate, never the time, so a lock or a new reference never makes the stamps
jump (a first version stepped to the reference's time and the stream did not start again). No server: it works on a direct cable
as through the room server's punched paths. AoO's sources and sinks are now set up with `kAooFixedBlockSize`: without it AoO's
dynamic resampling never ran (`dynamicResampling` was on, but did nothing). Same session after both: 0 underruns either way,
latency within 12-13 ms and 16.6-18.1 ms over 5 min (each direction kept the fill it started with: see the recentering below).
`test_clock_sync` (fit, election, malformed datagrams) and `test_simulation` (two nodes whose clocks are their sample clocks,
`"sample_clock": true`, 200 ppm apart, 5 ms buffer, 40 s: the stream breaks without, 0 underruns with). The 20 ppm quartz
tolerance and the 64 s window are ASSUMED fine for every board; a reference that leaves makes the others run on their own clock
for about 4 s until they lock on the next. The P4's live log prints the clock line. No blind packet duplication.

### Blocks between the audio and network threads

Blocks between the audio and network threads (`AooSession`, measured on two boards over a direct cable, Kemper AC30 FIR preset, 5
ms jitter buffer; the live log's `handoff:` line, mean and max of each second). Receive: the queue holds one block ahead
(`rxPrefillBlocks`); when the audio thread found it empty, the pump made up for it by queueing one more, which stayed for good,
one block (1.33 ms) more per such underrun for the life of the stream. A stream start had 3 to 6, so a received block was 2.3 and
3.5 ms old when played instead of about 1. The audio thread now drops the older blocks when the queue holds more than the prefill
(`rxQueueTrimmed`; `test_aoo_session`). AoO is given the time the audio thread queued the block (send) or asked for it (receive),
not the time the network thread runs. The audio thread wakes the network thread after it took its received blocks (so the next
ones are made while the chain runs) and after it queued its blocks to send (`IPacketTransport::wake`): on the P4 a task
notification to `net-wake` (core 0, priority 11), which sends one byte to the node's own socket over the loopback interface (at
most one waiting); the network task waits on its socket as before, and makes the received blocks before it sends. Waking only
after the block left the received block what the block left of its period minus the wake: 0.5 ms at 50% load, and in some phases
between the two boards about 2 blocks a second came too late (silence) for a minute. Without any wake (blocks made when packets
arrive, or after the 1 ms wait) 15 and 292 came late in 3 min on the two boards, depending on the phase between them: the blocks
the receive queue used to keep for good had hidden it, and one more block ahead would cost 1.33 ms. Send wait 0.25-0.40 ms mean,
0.8-1.2 ms max -> 0.17 and 0.25-0.43; received block 0.95-1.1 ms old -> 1.02-1.07 (max 1.1-1.3); 3 min: 0 late, 0 lost, 0 jitter
buffer underruns, network task never paused over 1.2 ms (live log: `network task longest pause`), audio 50% unchanged, also with
120 `describe` replies (15 KB each) on the serial link. A select() over the socket and an eventfd was tried first and again later:
with a 1 ms timeout it did not sleep, and the network task took all of core 0.

### Packet loss concealment

Host (Apple silicon), `test_concealment`, 48 kHz, blocks of 64, one block dropped and its samples never played (as when a late
block is trimmed). Largest sample-to-sample step around the gap (a click is a step far above the signal's own): a 220 Hz tone at
0.5, 0.01448 with the concealment against 0.01440 for the tone itself, the concealed block within 0.003 of the tone; a plucked
low E (six harmonics, decaying), 0.0029 against 0.0029 for the note, and 0.142 with the former fade-out (49 times the note's
step); two blocks dropped, 0.0088 against 0.0088, within 0.0026 of a note at 0.27. Before the level correction and the spread
join the plucked note stepped 1.5 to 3 times its own step at the join. Not measured: the search's time on the P4, a listening
test, chords and noisy sources (a mix, a distorted guitar), losses on the boards.

### Pauses of the network task

Pauses of the network task (measured with a task holding core 0 for 15 ms every 2 s, 55 s): AoO's jitter buffer held twice the
latency, so the packets that arrived at once overran it and the stream restarted (101-105 overruns, 30-35 underruns); its room is
now the configured latency plus `AooSessionConfig::sinkBurstSeconds` (30 ms, adds no latency; AoO's fill ratio is of that room, so
the live log's fill reads lower) and lwIP keeps 32 datagrams per UDP socket instead of 6 (8 ms of a stream; `sdkconfig.defaults`,
a build folder made before keeps its own value): 6-8 overruns, 6-10 underruns. A pause still plays as silence for its length. Not
done: the desktop node still polls; the received block could be made later and mixed after the chain (less age, a lost block if
late).

### Crackles in a room after a failed card mount

Board 1 (a microSD card that answers but has no FAT file system FatFs knows: error 13), encrypted room of two on a local network. The control task held one mutex for good since
the failed card mount (ESP-IDF 6.1, `sd_host_del_sdmmc_controller`). About 90-110 s after boot it inherited the network task's
priority (10, its own is 5) and kept it: longest network pause 1.1 -> 3-6 ms at every status line (5 s), 2 jitter buffer
underruns in 3-4 min. After 19 min of uptime: 48-49 ms at every status line, the receive ring full (about 10 datagrams lost each
time), 261 underruns, 158 overruns, the fill at 10-19 ms for a depth of 5 (the priority was not logged in that run: above 10 is
ASSUMED). With the mount on a task of its own, 7 min: 0 mutexes held, none inherited, pauses 0.9-1.4 ms after the start, 0
underruns, 0 overruns, ring never full. Not measured: longer than 7 min, a listening test.

### Core 0 in a room

Core 0 in a room (P4, FreeRTOS run-time statistics, throw-away build): the network task pumped AoO after every datagram, about
2,450 passes a second of about 230 us, 57% of core 0; with lwIP (15%), the screen (19%, it takes what is left by design) and the
wake relay (5%), core 0's idle task ran under 20 ms in 5 s, the task watchdog fired every 5 s, and its interrupt printed a
register dump (1.2 KB at 921600 baud, interrupts off) that stopped core 0 for 13.5 ms (64 ms the first time). That was the "13 ms
stall" seen before: the packets held back then reached the other board at once (overruns, the fill jumping). Now the network task
hands each datagram to AoO and pumps only on the audio task's wake or after 1 ms, and `AooSession::sendPending` does nothing until
a source has a new block or 1 ms passed: 45-50% of core 0, idle task 80-350 ms in 5 s. Still thin, so the watchdog no longer
watches core 0's idle task (`sdkconfig.defaults`; core 1, the audio, stays watched). Tried and dropped: skipping the AoO sinks of
empty slots (60 us each a pass, but a stream then started later with a fuller buffer, and a guitar test over AoO came out
resampled), lwIP's task on core 1 (core 0 idle 1.3 s in 5 s, but blocks over budget on the audio core at every boot). Three boots,
90 s each, room server on: 0 watchdog, longest network pause 1.4-1.5 ms, 0 lost, 0 underruns, audio 50-52% mean, 64-69% worst, 0
blocks over.

### Jitter buffer recentering

Jitter buffer recentering (`AooSessionConfig::recenter`, on): the fill a stream settles at depends on how it started (the two
boards: 0.5 to 0.9 of the depth by session; the Paris - Nantes session kept 12-13 and 16.6-18.1 ms), and nothing else moved it.
The pump averages each received stream's fill over 1 s (AoO's fill ratio times its room, read every 8 blocks), and when it is more
than 0.5 ms from the stream's depth (until it is back within 0.15 ms) stamps that sink's clock (only the sink's) 50 ppm fast or
slow per ms of error, at most 300 ppm (0.5 cent, ASSUMED inaudible), so AoO's resampler drains or fills it without a gap. Nothing
for 1 s after a stream starts or the depth changes. The gain: AoO's rate estimate lags 3-4 s, and 80 ppm per ms or more oscillated
in the simulator. `test_aoo_session`: the path's delay steps by 4 ms, the fill stays 4 ms off without, comes back within 0.6 ms
with, no underrun; in `test_simulation` (200 ppm, no relayed clock) it carries the drift on its own (a standing error of 4 ms at
its limit), with the relayed clock it has nothing to do. Live log: `fill`, `min`, `depth`, `recentering`. Boards (direct cable):
the fill within 0.5 ms of the depth on both sides, 0 to 57 ppm. A -> B through the cable (the probe of the live I2S paragraph,
three boots, a throw-away build): 109-126 samples after the cable, against 80-89 in that paragraph (depths not compared run for
run; not explained yet). The live log's `min` is the lowest fill of the last whole 5 s window, computed by the network thread: it
used to be reset by every `stats()`, and with three readers (the status line, the screen, the control protocol) the status line
often found nothing (it printed -1000).

Overshoot and a depth stuck at 5 ms (two boards on a direct cable, room of two, main at 78d2a91): after a boot the
probe sets about 3 ms, the stream had settled about 2 ms above it, and the recentering drained it: A's 1 s average fill went
4.76 (+89 ppm), 3.75, 2.84 (0 ppm), 2.42 ms for a 2.98 ms depth, its 5 s minimum 1.58 then 0.16 ms; on an earlier boot one
underrun at about 55 s raised A's depth to 5 ms for good. AoO's rate estimate lags the stamps, so the fill kept falling after the
rate came back to 0. The simulator shows the same (`test_aoo_session`, 2 ms above a 3 ms depth): lowest average 2.85 ms. Steering
on the error 3 s ahead (`recenterLeadSeconds`): lowest 3.06 ms in the simulator; on the boards (200 s) B settled at 3.26-3.30 ms
for 3.21 (it ended at 2.1-2.4 before), A at 2.83-3.19 for 3.06-3.22, no drift below the depth. An integral term (4 ppm per ms and
second) was tried: it held its bias in the dead band and drained the simulator's fill to 2.44 ms; dropped. The depth now comes back
down: after a raise to 5 ms, A went back to 3.22 ms 30 s later (t = 162 s).

What remained on A: its fill swung about 1 ms under its average in every 5 s window (B's under 0.1 ms), with dips to 0.6-0.9 ms
every 20-50 s, and it underran at about 130 s and 218 s (depth 5 ms again, each time back down 30 s later). Once in the room, A
(FIR amp clean, 50% of its block; B: LSTM 12 + cab, 10%) had one block at 220-260% of the budget in almost every 5 s window, always
while the previous status lines printed, never during a screen redraw. The cause was the live log's per-task line: FreeRTOS's
`uxTaskGetSystemState` held the kernel lock for 3.4-4.0 ms (20 tasks: it scans each task's unused stack inside the lock), and
the audio task, waking the network task at every block of a room, waited for that lock. Each task is now looked up by name and
read without the scan (`vTaskGetInfo`, its stack scanned with `uxTaskGetStackHighWaterMark` outside the lock). After (200 s, both
boards from boot): A's worst block in the room 78% of the budget, 0 over; A's 5 s minimum fill within 0.1 ms of its average
(3.16-3.28 ms for a 3.12 ms depth), B 3.53-3.59 for 3.22; no underrun, depths stayed at the measured 3.1-3.2 ms.

### AoO called from one thread only

Only the network thread calls into AoO; `AooSession::stats()` (any thread) reads what that thread publishes (active streams, fill
ratio, drift). It used to ask AoO for each sink's fill: on ESP-IDF a sink's per-source lock is a pthread rwlock whose try-lock
fails while another thread is inside it, even a reader, and AoO's process then leaves that block silent and skips the next one to
catch up, counting nothing. A player heard it as small clicks on loud attacks (a song sent by B in Audio mode, board A receiving
through the room server, every 5-20 s); a recording on A held 64-sample blocks of exact zeros on both channels while every counter
stood still. Turning off AoO's resampling on A changed nothing; after the fix the same song played clean by ear, and 30 min on A:
about 440,000 packets, 0 lost, 0 jitter buffer underruns, 0 late blocks. The live log adds `xrun blocks` (AoO's empty blocks) and
`sink silent` (a sink with a stream that made no block); neither has moved since.

### Room encryption

Measured on an ESP32-P4 rev v3.2 at 400 MHz (Waveshare ESP32-P4-ETH), ESP-IDF 6.1, the firmware's memory setup (code and data
in PSRAM, 256 KiB L2), probe `platforms/esp32p4/probes/room_crypto` (`./run.sh flash`) on core 0 at the network task's
priority, 2000 datagrams per size (seal and open), 10 s of 64-frame blocks per room size. Known answers of every primitive
pass on the board (SHA-256, HMAC, HKDF, ChaCha20-Poly1305 RFC 8439, X25519 RFC 7748, ML-KEM-768 round trip, random source).

AES-256-GCM through PSA Crypto (the AES engine; one-shot `psa_aead_encrypt`), tried first and dropped:

| datagram | seal mean / max | open mean / max |
|---|---|---|
| 31 B (clock ping) | 58.1 / 64.6 us | 59.0 / 66.0 us |
| 448 B (stereo 24-bit block) | 165.9 / 172.8 us | 166.1 / 172.4 us |
| 512 B (AoO's largest) | 181.7 / 187.6 us | 182.6 / 188.7 us |

A fixed cost of about 50 us per call (key, lock, DMA and cache sync of the buffers), then about 0.27 us per byte: a room of 4
(3 peers: 3 seals and 3 opens per block) took 74% of core 0, 8 peers 198%. ChaCha20-Poly1305 in software (Monocypher):

| datagram | seal mean / p99 / max | open mean / p99 / max |
|---|---|---|
| 31 B | 21.2 / 25.9 / 26.6 us | 22.6 / 27.4 / 28.8 us |
| 256 B | 41.1 / 45.8 / 46.7 us | 42.6 / 47.3 / 48.0 us |
| 448 B | 61.5 / 66.1 / 67.7 us | 63.2 / 67.7 / 68.2 us |
| 512 B | 68.4 / 73.0 / 73.9 us | 70.1 / 74.6 / 75.6 us |

Per block (each peer's datagram sealed and one from each opened, 448 B): 1 peer 124.7 us mean, 130.3 max (9.4% of core 0); 3
peers 374.3 / 377.8 us (28.1%); 8 peers 998.5 / 999.6 us (74.9%, a stress figure, not a P4 capacity). Seal plus open of one
block is 125 us, over the 100 us asked: met for one side (61-63 us), not for both. Handshake costs: X25519 5.81 ms, Elligator
2 0.44 ms, ML-KEM-768 keypair 4.01 ms, encapsulation 3.82 ms, decapsulation 4.07 ms, a new sender's key (HKDF) 0.14 ms; the
admission of a member with its first room key took 22.8 ms on the initiator and 17.6 ms on the responder (both engines in one
task), at most 8.9 KB of heap. Memory: `EnvelopeOpener` 3960 bytes (16 senders), `EnvelopeSealer` 56 bytes; the probe task
used 20.5 of its 32 KB of stack.

Two boards on a direct cable (link-local addresses, no room server reachable), firmware in live mode (LSTM 12 + cab), a room
made on one (`room.create` over the USB cable), joined by code on the other (`room.join`): one handshake each, the smaller
member id coordinator, one room key shared; about 15000 envelopes each way in 20 s with 0 forged, 0 replayed, 0 unknown key, 0
plain datagrams accepted; streams 1 each way, 0 lost, 0 jitter buffer underruns, clocks locked. Live log maxima (the network
task preempted included): seal 192-311 us, open 494-588 us (a new sender's key derivation included). The `room-sec` thread
left 13.3-14.3 KB of its 32 KB unused. The jitter buffer measured 4.08 and 4.48 ms (Guitar, and Audio once every mode got the
short buffer; it had kept the package's 10 ms).

ChaCha12-Poly1305 (same probe, the ChaCha core written in `libs/crypto/src/chacha_poly.cpp`, Poly1305 from
Monocypher): seal 31 B 14.5 us, 256 B 33.4, 448 B 51.2 (open 52.3), 512 B 57.1; the same code with 20 rounds 54.0 us at 448 B
(Monocypher's ChaCha20 61.5). In tight loops, 448 bytes of keystream take 23.0 us at 12 rounds and 36.0 at 20, Poly1305 over
them 14.3 us; the loops of the probe alternating seal and open (code in PSRAM, the cache differs) show less of that. Per block,
448 B: 1 peer 103.4 us (7.8% of a core, against 124.7 with Monocypher's ChaCha20), 3 peers 310.2 (23.3%, against 28.1%), 8 peers
827.4 (62.1%). Known answers on the board: RFC 8439 2.8.2 with 20 rounds, the ChaCha12 zero-key keystream block.

Core 0 in an encrypted room of two boards (FreeRTOS run-time statistics in the live log, LSTM 12 + cab, the
counters over 5 s): board 1 network task 68%, lwIP's tcpip 13%, emac_rx 3.5%, wake relay 5%, screen 5%, idle 0; board 2
network task 61.5%, idle 10%. Alone (no room) the screen has 12% and core 0 is 81% idle. Inside board 1's network task, per
second: about 1600 pumps of 178 us (28.7% of the core: AoO's blocks, its three sinks and its source), AoO's sends 189 us per pump
of which the encryption and sendto are part (AoO's own share about 20.6%), 900 datagrams opened at 64 us (5.8%), 900 sent through
sendto at 60 us (5.4%), 900 sealed at 50 us (4.5%). The package's `lan` room (one slot, plain, alone): network task 17%, idle 52%;
`net` (three fixed slots, plain, peers unreachable): 41%, idle 21%. Tried and dropped: sending AoO's idle messages only after 1.5
blocks (the two wakes of a block are 1 ms apart, the first 0.33 ms after the previous send: there was one send per block
already), lwIP core locking (`CONFIG_LWIP_TCPIP_CORE_LOCKING` and its input variant: tcpip 15 -> 7%, the network task and
the wake relay took the work, idle unchanged at 22%). The security thread's stack read 133 and 297 bytes unused on a
coordinator once (32 and 48 KB), 29732 of 48 KB after a reboot and about 13 KB of 32 KB in the first session; the list of every
task's stack never showed it under 2 KB: the reading by name most likely found another task (not proven). 48 KB in PSRAM kept.

Room bench in the ESP32-P4 emulator (`probes/room_bench`, 400 MHz, AoO in PSRAM as in the firmware, Audio
mode, 48 kHz, 64-frame stereo blocks, 24-bit on the wire; lwIP not included), us per block and member: 2 members 499 (pump
175, send 250, receive 74), 3 members 754, 4 members 1013. Inside, for 4 members: three sinks with a stream 303 (101 each),
the source's send 382 of which the seals 150, the opens 155. The emulator's seal (50 us) and the board's (50 us) agree.
Without AoO's dynamic resampling (an experiment, not kept) the three sinks took 60 us: the resampler was 81 us per stream.
16-bit on the wire: 807 us (the source's own send 102 instead of 231, smaller datagrams to seal); 32-bit float: 1161 us
(two datagrams per block). The cause: AoO's resampler and int24 encoder in double precision, which the P4 does in software.
With the single precision patch (`third_party/patches/aoo`): 2 members 301, 3 members 496, 4 members 695; a sink with a
stream 41 us, the source's own send about 50 us. Output against the unpatched AoO (host, one minute of two sines through the
cubic resampler at 0, 20, -150, 300 and 5000 ppm): at most 6e-8 apart, 146 to 157 dB below the signal; the int24 encoder over
33.5 million samples from -1.2 to 1.2: 89.6% identical, at most 1 LSB apart (AoO scaled by INT32_MAX, not 2^31).
On the two boards (encrypted room of two, same presets as the core 0 figures above): board 1 network task 68 -> 55%, the
screen 5 -> 17%, idle 0.6%; board 2 network task 61.5 -> 46.5%, idle 10 -> 25.5%; no underrun while playing. Less than in the
emulator: a sink with a stream takes 64-69 us there (41 in the emulator), and on board 1 (its audio core at 54%, the screen
drawing) a seal 75-85 us against 50 on board 2: PSRAM and the shared cache, which the emulator does not model (ASSUMED cause).
Board 1 per block: the two pumps 296 us, of which AoO about 113; the sends 284 (seals 85, sendto 60, AoO about 110).
Pump parts on board 1 (us per pump, two pumps a block): clock 14.6, AoO session 91.2, security 26.8 (two mutexes and a
std::deque made at every call), room server 4.3, discovery 4.6. With the housekeeping at most every 2 ms: clock 12.2 (its
time stamp still at every pump), session 91.9, security 7.7, room server 1.4, discovery 1.4; network task 55 -> 51.7% of core
0 (board 2: 46.5 -> 43.9%), idle 3.5%.
Raw UDP (lwIP's raw API under its core lock instead of a socket and the loopback wake), two boards in a room of two, 5 s
windows, core 0: board A net 53.1% + tcpip 14.2% + net-wake 5.1% + emac_rx 3.8% = 76.2% -> net 44.7% + emac_rx 4.1% =
48.8%, idle 1.4 -> 30.0%; board B 62.3% -> 48.2%, idle 26.1 -> 40.1%. A send (udp_sendto under the lock) 60 -> 32 us, a
received datagram 3.3-3.6 us in the receive callback (copy into the ring). No drop, underruns 0 and 1. The wake datagrams
(two per block through the loopback interface, sent by net-wake and processed by tcpip) were a large part of what the
tcpip task did.
The network task's own profiling (clock reads and 64-bit atomics at every part, seal, open and send), two boards in a room
of two: network task 42.9 -> 36.8% (A), 41.6 -> 35.2% (B) with it off, about 80 us per block. Off by default on the P4
(CONFIG_JAMZERO_NET_PROFILE). Core 0 without the screen, everything so far: A net 36.8 + emac_rx 3.9 = 40.7% (76.2% before
the raw UDP), B 39.0% (62.3%).
Time stamps in integers (the clock's AoO time, NTP to microseconds and back, the P4's esp_timer to NTP: double arithmetic
is a library call on the P4): clock part of the pump 13 -> 7 us per pump, network task 44.9 -> 42.9% (A), 43.0 -> 41.6% (B).
Rounding to the nearest microsecond matters: truncating took the 200 ppm drift test's tone measure from 0.458 to 0.445.
lwIP and the Ethernet driver in IRAM (CONFIG_LWIP_IRAM_OPTIMIZATION, ..._EXTRA_..., CONFIG_ETH_IRAM_OPTIMIZATION): no
measurable change (emac_rx 4.0-4.8%, a send 31-34 us), dropped.
Shared envelopes (one seal per block for every member), emulator room bench, the same build with and without, us per
block and member: 3 members 496 -> 463 (send 183 -> 143, receive 147 -> 153), 4 members 693 -> 629 (send 259 -> 174, of
which seals 150 -> 57; receive 222 -> 242, opens 155 -> 172: about 77 bytes of entries more per datagram). A first version
compared the datagrams byte by byte: 4 members 673 us, the loop costing most of what the seals saved; 16-byte memcmp first.
Two boards (a room of two: nothing shared) unchanged: network task 53.1% (A), 46.0% (B).
On the host the same bench gives 3.2 us (2 members) and 6.8 us (4 members), the seals and opens over half of it: its
proportions do not say what costs on the P4.

Receive underruns in the encrypted room: the network task, woken by the audio task, first drained what waited in the socket
(up to 16 datagrams, each now opened, about 60 us) before making the block. Same firmware, 60 s: plain room (`lan`) 1 and 0,
encrypted room 911 (about 15 a second, each a missed block, faded out) and 0, depending on the phase between the two boards.
Making the block as soon as the wake is seen in the socket: 27 and 0 in 120 s; also reading the wake counter after each
datagram: 0 and 0 in 3 min, the received block's age back to the plain room's (rx handoff mean 828 us against 831). The
startup count (about 8000 per boot) was each empty slot counting every block before the board had its address (11 s of
AutoIP on the direct cable; a device room has 3 slots, the package's `lan` 1, hence 8334 against 2853); counted only while a
source sends, it is 0.

## ESP32-P4 board

### Display

A first version drew the whole 32-bit frame (1.2 MB of PSRAM) and copied it by CPU: the audio went from 49% to 87% mean with about
1,300 blocks over budget per 5 s (the shared L2 cache, ASSUMED); the panel refreshing alone costs nothing measurable (49.3%).
Measured with the bands (Marshall 1959 FIR preset, no guitar): audio 49-50% mean, worst 56-90% while the screen redraws, 0 blocks
over after the first; a full screen takes 100-140 ms to draw (slow), a tab or button 12-40 ms; internal RAM 80 KiB free at worst
(the LVGL pool, 500 KiB, is in PSRAM through `jamzero_lvgl_pool_alloc`). Commands from the screen run on the control task (see P4
threads): flash reads and writes switch the cache off, which a task with a PSRAM stack must not be running (a flash write from the
UI task reset the board in a loop). LVGL at -O3 draws a full screen in about 103 ms, at -Os in 112 ms: the time is not in LVGL's
code generation (the waits for the 2D DMA per band, or the widget rebuild, not measured apart yet).

Late blocks while the screen draws (board, live I2S, "AC30 Top Boost": NAM A2-Lite and a 2048-sample cab IR, no
guitar, Home screen). The live log counts the blocks over budget that end while the UI task is in its update. At first: mean
68-70%, worst 126-169%, 25-85 over per 5 s, nearly all while the screen drew, and windows of 5 s with none: the Home count
"Audio: N late blocks" changed every 500 ms, each change a redraw, each redraw a few late blocks. Steps, each on the board:

| Change | Mean | Over per 5 s | Redraw |
|---|---|---|---|
| Start (bands of 16 lines in PSRAM) | 68-70% | 25-85 | 22-25 ms |
| Band and rotated copy in internal RAM | 68% | 0-13 | 22 ms |
| 8-line band in the LP SRAM, 1 ms between bands | 68% | 0-18 | 75-80 ms |
| The same without the DMA copy (screen frozen) | 68% | 2-9 | 79 ms |
| Styles set only when they change (bands back in PSRAM) | 68% | 18-31 | 9.7 ms |
| + view model built on a new state or every 250 ms | 64% | 18-52 | 9.7 ms |
| + every 500 ms, the count changes once per sample | 63.5% | 10-25 | 10 ms |

The copy is not the cause (no fewer late blocks without it): the CPU's drawing is, through the L2 cache the audio shares.
Building the whole view model at every frame (50 a second, about 4.4 ms each in PSRAM) cost the audio 4 points of mean
load by itself. Host: one count change redrew 37,560 pixels on Home (the tab bar restyled) and 166,320 on Presets (every row),
now 4,152 and 0. Last run: no tx underrun in 60 s (the DMA's second buffer absorbs a block up to about 200%). The internal RAM
bands were dropped (20 KiB of internal RAM, and a preset change then left 0 bytes free at worst). Not done: a redraw still
costs one or two late blocks, so the count keeps itself alive. Fixed: NAM history in internal RAM, below.

### Touch

does not match its axes: x runs along the 640-pixel side, both reversed, scales 1.36 and 0.70. The mapping is a fixed affine fit
per way up, measured on the first panel (ASSUMED the same for every panel of the model): the normal way up, five targets, 9.9 px
at worst; turned, 9 targets tapped 8 times, mean error per target 0-13 px. Turning the normal fit by 180 degrees instead put every
tap 26-38 px too low: a fit holds where a finger lands against what it aims at, which does not turn with the panel. Turned, the
raw y stops at 639, which is screen y = 451: the lowest 29 lines all read as 451 (a control there must be taller than that); the
normal way up loses the same edge of the glass.

### AoO's 64-bit atomics

Checked: 10 leave and join cycles then 2 min, no watchdog, both boards connected. Audio in a two-board room (Marshall 1959 FIR)
54-59% mean, 71-90% worst, 0 blocks over; an A/B with the spinlock build was not read (the boards' logs came back empty after the
flashes), so the cost of the change is not measured.

### Cache arbiter livelock

At boot it hit the ROM memset of `prvInitialiseNewTask` on 28 of 60 resets (two v3.2 boards). `esp_platform.cpp` sets the L1
D-cache back to round-robin in a constructor (Espressif's recommendation; L2 unchanged): 0 of 160 resets. Cost measured on the
board: `nam-lite-cab` mean +2.7% (p99 97% -> 101%, 7 blocks over budget), the paced LSTM run p99 86% -> 96%; the other presets
within 0.5%. Drop the constructor once ESP-IDF ships its fix.

### Control stacks

In live mode every command (screen, USB cable, TCP) runs on the control task (`esp_commands.hpp`: the others hand it over and
wait), the only task with a large internal stack (48 KB; 22 KB never used after mode and preset changes). The serial and TCP
control threads keep 16 KB (12-15 KB never used), the screen has no worker of its own. It used to be three 48 KB internal stacks:
the screen's worker, created on the first tap, failed once internal RAM was fragmented (largest block 45 KiB), and every command
from the screen then answered "Cannot ..." without a reason. The live status prints every control-side stack's unused bytes.

### Internal RAM and mode changes

Internal RAM and mode changes: blocks under `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` go to internal RAM first. At 4096 one node
instance (Jam, a FIR amp preset) took about 100 KB of it (graph 30, preset parse 25, chain 46), and the controller freed an old
instance only after the next build, so a second mode change held three: internal RAM reached 23 bytes and FreeRTOS could not
create the new device's mutex (a crash in `Device::addListener`, every second change, already in the firmware before the screen).
`NodeController::build` now frees retired instances first and the live loop does it every 5 s. Measured on the board (6 changes,
then 30 s): at 4096 internal RAM was still 5-26 KiB free with a minimum of 0; at 1024 (the setting now) 150-184 KiB, audio mean
50.1% -> 50.7%, worst block 58-79% -> 63-89%; at 512, 175 KiB and 51.5%. The first blocks after a change are late in all three
(7-16 per change, cold caches). AoO allocates its blocks one by one, under that threshold, so they went to internal RAM too: with
stereo streams a room took it from about 148 to 42 KiB free (largest block 31 KiB), and a change to Monitor crashed the board
(`pthread: Failed to create task`; once a load fault in the network task, likely the same shortage). The P4 now builds AoO with
`AOO_CUSTOM_ALLOCATOR` and gives it a PSRAM allocator (`aooPsramAlloc`, `initAooRuntime`): in a room 122 KiB free in Audio, 97 KiB
in Guitar, at least 61 KiB through Audio, Monitor and Guitar changes; the network task's longest pause stayed 1.4-1.5 ms. Its cost
on core 0 is not measured (with stereo streams, before this change, the network task took 59% of core 0 and its idle task did not
run in 5 s).

### Audio path latency

Audio path latency (`probes/loopback_latency`: a cable from the shield's output to its input, the input copied to the output and
an impulse every second; the echo's distance in samples is the whole path: output DMA queue, DAC, cable, ADC, input DMA; no
processing): with 4 DMA buffers of 64 frames 278.3 samples (5.80 ms), 3: 215.3 (4.49 ms), 2: 151.2 (3.15 ms), identical over 8
impulses; line and instrument inputs within 1.2 samples. Each output buffer is one block; the rest is one block in, one block out
and about 23 samples (0.48 ms) of codec filters and analog path. `EspI2sPort` now uses 2 (`setDmaBuffers`), with `auto_clear` (a
late block plays silence, not the previous block again) and a count of those (`I2sStats::txUnderruns`, "tx underruns" in the live
log). The margin is about one block: checked on the board in live mode cycling every preset 20 s each (after the UI redraw fix and
the planar NAM kernel): 0 tx underruns while playing NAM Lite + cab (62% mean), NAM Lite amp (47%), FIR (46-49%), LSTM 12 (61-72%)
and LSTM 8 (49%), blocks up to 143% included; a change to a NAM preset underruns 4 blocks once (the first block after it takes up
to 270-320%), and the switch from LSTM 16 to NAM Lite + cab 65-71 (with LSTM 16's own). Those first blocks now fall in a silence:
the amp holds its output at zero for 10 ms between the old model's fade-out and the new one's fade-in, the new model running
(`NeuralAmp::setHoldMs`), and `NodeHost` does the same between two instances (a mode change; `holdFrames`, 480). A late block in
that silence plays silence; heard during the fade-in it clicked. Not listened to on the board yet. LSTM 16 + cab (95% mean) does
not fit: 10-20 underruns per 5 s (not guarded: see Stage guard). The local monitoring latency is that round trip plus the chain's
own (FIR amp 3 samples, pitch stages about a period); not measured through the whole firmware yet.

### Live I2S

Live I2S audio is behind `CONFIG_JAMZERO_REAL_I2S` (default off). First run on the board (shield fitted, a passive guitar on the
Hi-Z input, nothing on the output, preset lstm12-cab, volume -20 dB): the codec starts in 768 ms (input settle included), 48 kHz
in and out, 0 rx overruns and 0 tx timeouts once the audio runs, 0 clipped samples. Guitar on the left input: strings muted -80 to
-83 dBFS RMS (peak -66 to -71), played hard peaks of -16 to -22 dBFS (RMS -34 to -43): at least 16 dB of headroom, so +6 to +9 dB
of PGA could be used (tried, not kept: below). Input noise, Hi-Z, nothing in the jack or a guitar plugged in: -86.6 to -86.8 dBFS
RMS (peak -73), the converter's own: a +9 dB PGA (throw-away build) raised it to -85.7 dBFS only, about 8 dB of signal-to-noise,
but a player's guitar with a treble booster then peaked at 0 dBFS. So instrument mode runs the PGA at +3 dB and the ADC's digital
volume at -3 dB (`AudioShieldConfig::instrumentPgaDb`, applied while the ADC is muted around a mode change): the same level, about
3 dB less noise, heard as slightly less hiss in an A/B on the board; that guitar peaked at -3.2 dBFS at 0 dB, so +6 would clip. A
high-gain model brings that floor up to an audible hiss between notes: its preset needs the gate. Both shields, screen on: -86.8
dBFS RMS with nothing in the jack, a guitar at volume 0 or at full volume strings muted (-86.6). Processing per block (the I2S
read and write waits subtracted, `MeterInput` / `MeterOutput`): mean 68%, worst 73%, against 72% p99 in the synthetic bench. The
DMA runs during the package import before the audio task reads, so about 9900 rx overruns are counted at start (reported apart).

### Live I2S: listening, two boards, latency with real audio

Listened on the board (a user's preset: pitch sequencer + a Kemper FIR profile + gate, at 0 dB): sounds right; output peaks about
-13.5 dBFS, processing 60% mean and 72% worst, 0 clipped, 0 overruns over 3 min; the gate gives exact silence when not playing.
Two boards with shields in Jam (room `lan` with an `auto` peer, a Kemper Marshall 1959 profile, direct cable with AutoIP): the
guitar on board A is heard on board B; both report one stream, a measured jitter buffer of 3.1-3.9 ms, about 30,000 packets each
way in 45 s, 0 lost, 0 resent, 0 underruns; processing 48-49% mean, 54-62% worst (first block after start excepted). Latency with
real audio (throw-away probe, after the handoff work; a cable from A's output to B's input, Kemper AC30
FIR preset, 5 ms jitter buffer, 2 DMA buffers): each board adds a click to its input every 200 ms; B finds A's click on its input
(through the cable) and in the stream it receives (not played, so nothing loops back), both on B's sample count. The stream came
80-89 samples (median 84, 1.75 ms) after the cable, over 206 clicks. With the loopback figure below (151 samples from an output
write to the input, ASSUMED the same on both boards), A's guitar to B's ear is about 151 + 84 + 151 = 386 samples (8.0 ms), of
which the network from block to block about 4.9 ms. One direction and 40 s only.

### microSD card and recording

Measured on a 16 GB FAT32 card: mounted in 43 ms (4-bit, 20 MHz), read 6.9 MB/s, write 3.2 MB/s, rename and read-back correct, a 5
MB package imported in 82 ms. The normal firmware still loads its package from flash: booting from the card (with the flash
package as fallback, and presets saved to the card) is not built yet. Live mode mounts the card and takes its audio files and
recordings from `/JamZero` (`PosixFileSource(root, writable)`: writes go through a temp file and fsync, folders are created, a
file being streamed is closed before it is renamed or deleted); without a card there is no file and no recording. At boot it
creates `JamZero/`, `JamZero/tracks/` and `JamZero/recordings/` on the card (the desktop package gets `recordings/` too), and an
empty Player screen says where files go. Recording on the board (Marshall 1959 FIR preset, 24-bit stereo, the same 16 GB no-name
card): at the default 20 MHz the card lost a command response after 2-3 min twice (`SD_TRANS ... unhandled: 00000100`, a response
timeout), then stayed in its receive state and every write failed; ESP-IDF's wait for the card (`sdmmc_wait_for_idle`) polls it
for 5 s with few yields, which starved core 0 (task watchdog) and made the audio core late (28-42 blocks over budget per 5 s, up
to 160%). the bus was then run at 10 MHz: 6 min recorded, 0 errors, 0 ms lost, 0 blocks over budget and 0 rx overruns (processing
mean 50%, worst 70%), slowest card write 420 ms (over 100 ms in 27 of 75 windows of 5 s; the 2.7 s ring covers it). One run each
way, one card: not yet proof. Recordings are written by their own task (`recorderTaskMain`, core 0, priority 6, every 20 ms;
`ControllerSettings::recorderThread`), so a card that hangs stalls the recording, not the track or the tuner. The same failure
came back at 10 MHz, every time within 2 s of starting a recording while the Player screen rescanned the card every 2 s (the 6 min
run had no rescan), so `RescanLibrary` now leaves the card alone while it records or plays (the stop reads the list again). In a
scripted run (no window, a rescan request every 2 s, rescans skipped while recording) the card failed at the start of a recording
that followed 36 s of rescans (the first start was lost in a reset), and a run without any scan (recordings of 20 s, nothing else
on the card) failed 11-16 s into the third recording: the scan is not the trigger. Writes were then made easier on the card (the
WAV header padded with a JUNK chunk so the audio starts at byte 4096, whole chunks of 16384 frames = 96 KiB, unbuffered on the P4,
sizes and sync every 10 s instead of 2 s; a recovery keeps whole 12 KiB blocks so later writes stay aligned): the card still
failed 1 s into a recording (before the first sync), so the write pattern is not the cause either. The audio stayed clean
throughout (worst 75%, 0 blocks over). A remount does not bring that card back (it fails again within a second, then reads fail
too); only a reset does, so the remount does not cut the card's power. A second card of the same brand and model (QUMOX 16 GB, CID
name "asdfg") failed the same way 2.5 s into its first full recording. The same card on a MacBook's reader took the same pattern
(10 files of 30 s, 96 KiB uncached writes at real-time pace, header and fsync every 10 s, a throw-away script) without an error
and read back intact, with write stalls of up to 530 ms: the card copes, the board side does not. On the board the first error is
a response timeout reported while the driver is idle (the controller's automatic stop after a multi-block write, ASSUMED), then
the card sits in its receive state. `mountSdCard` now runs the bus at 5 MHz: the same card, 9 recordings of 30 s in a row (the
tenth start was lost to boot log lines), 0 card errors, 0 ms lost, slowest write 496 ms, audio mean 50%, worst 80%, 0 blocks over
budget. (The lines have the board's 51 kohm pull-ups besides the internal ones.) Then, at 5 MHz, a recording made by hand (guitar
played, remote window open) failed 6 s in the same way, and the remount did not hold: 5 MHz makes it rarer at best, the cause is
not found. The remount had only switched the LDO (the IO bank) off, never the card: `remountSdCard` now powers the card off
through GPIO45 for 300 ms (lines held low so they do not feed it; ASSUMED long enough for the 10 uF to drain) before mounting it
again. The next run (9 recordings of 30 s) had no failure; in later live runs the card came back after the power cycle and failed
again at its first write. A throw-away firmware writing like the recorder (padded header, 96 KiB chunks from PSRAM at real-time
pace, sync every 10 s, 5 MHz, 10 files of 30 s) with chosen parts of the firmware running: alone, with the shield (ES8388 over
I2C, I2S full duplex on core 1), with Ethernet started, with an 8 KB JSON-like line on the console UART every 100 ms, and with all
of these plus the round-robin L1 D-cache setting and a PSRAM copy load on core 1, the same card passed 10 of 10 files every time
(slowest write 68-127 ms, one 0.5 s stall). So the card, the board, the shield, Ethernet and the serial traffic are not the
trigger on their own: what is left is the firmware's own use of the card (several tasks, the recorder's write path, the work
around a recording start). The JSON of the control protocol now lives in PSRAM on the P4 (`control::setJsonHeap`): a remote window
had taken internal RAM to 0 bytes free (and a crash in the serial control task followed); with it the minimum stayed at 78-83 KiB.
The SD driver's bounce buffer is preallocated (8 KiB internal) instead of allocated per write. After a write error the recorder
calls `ControllerSettings::recoverMedia` (the P4 remounts the card under `PosixFileSource::remount`, which every card access waits
for: a remount during a scan crashed the board) and goes on in the same file (`IFileSource::reopen`), the unsynced audio counted
as lost; the ring is 10.9 s on the P4 (4 MiB of PSRAM) to cover the driver's 5 s wait. Remount measured once: 91 ms. Card trace
(`esp::dumpCardTrace`, `esp_platform.cpp`): the P4 file source times every access to the card (task, operation, file, offset,
size) in a ring of 64 and prints it when a write of the recording fails or a remount fails. It showed the cause: nothing else
touched the card; the recorder's own multi-block writes failed, at the second to the fourteenth 96 KiB chunk (the response to the
controller's automatic stop timed out, then the card stayed silent), also with 4 KiB writes, with the screen not started and with
the chunk copied to internal RAM first (so not the screen nor the SDMMC DMA reading PSRAM). The recording is now written one
512-byte sector at a time (single-block writes, no stop command): 3 x 25 s, 2 x 30 s and 90 s without an error or a lost
millisecond. The cost: a 96 KiB chunk takes 0.3 to 2 s (the 10.9 s ring covers it; 90 s kept up), and the audio mean rose from
50.7% to 54.8% while recording (not explained). This is a workaround for cheap cards: why their multi-block writes fail on this
board and not on a MacBook's reader is not known, possibly a power limitation of the card supply (ASSUMED, not measured). The
remount still does not bring the card back after such a failure (only a reset does).

### Internet rooms test

Measured on a board behind a home router (the server on Fly.io, from the separate `jamzero-relay` repository): DNS 12 ms,
connected in 123 ms, room joined. The lease took 22 s: AutoIP gives 169.254 after two DHCP requests and DHCP then retries more
slowly behind it (`CONFIG_LWIP_AUTOIP_TRIES=2`, chosen for the direct cable). Not tested: a second member meeting the board
through NAT, and the node itself (in a room) using the client.

### Two boards (pair test)

Measured on two Waveshare boards over a direct cable (synthetic audio, no shield, preset lstm12-cab, `bit_depth` 24): 169.254
address after 11-13 s (two unanswered DHCP requests, `CONFIG_LWIP_AUTOIP_TRIES=2`; the same address at every boot), the other
board's stream within about 1 s, each heard the other's tone, about 22,600 packets each way, 0 lost, 0 resent, at most 1 jitter
buffer underrun (at start), p99 76% of a block, 0 blocks over budget once the first blocks after the mode change are past (those
reach 120-225%: cold caches with a new graph). Latency (same test, after the tone phase): each board sends a 1 ms click at every
multiple of 200 ms of its own clock; the clocks are related by NTP-style UDP pings every 50 ms (offset from the shortest round
trip within 1 s, which follows crystal drift); the receiver times the onsets on its output with its own input muted. Times run
from the block read (input) to the block write (output): no codec, no I2S. Measured (lstm12-cab, Jam: 5 ms AoO jitter buffer,
64-frame blocks): B -> A 13.8 ms (13.79-13.95), A -> B 10.9 ms (10.84-10.96, one outlier at 109.7 ms not explained), the same
board's input to its own output 0.97 ms (block processing and the detection), ping round trip 0.29 ms. The two directions differ
by the jitter buffer fill each session settled at (A 0.75-0.88, B 0.50-0.63) and the receive queue; how a session starts decided
it (now re-centered: see network_aoo). The converters and I2S at both ends add about 3.2 ms (measured later with a cable: see the
live I2S paragraph). With the measured jitter buffer (same test, audio running without a pause between the phases): the depth
dropped from 5 ms to 3.90 / 3.68 ms after the 2 s probe, 0 underruns and 0 losses after that; latency 7.55 ms (B -> A) and 9.19 ms
(A -> B). A fixed 2 ms depth gave 6.7-7.4 ms on the same cable. The two directions differed by the fill each session settled at.

## Neural models

### LSTM models (dropped)

Dropped with RTNeural (the host reference engine). The last figures on the board, live mode, 64-frame blocks
(ESP32-P4 board, Audio path latency): LSTM 8 49% of the block, LSTM 12 61-72%, LSTM 16 + cab 95% (did not fit: 10-20 underruns per
5 s). The measurements below that name an LSTM preset (`lstm12-cab`) were taken with it: the bench package now starts on
`fir-crunch`.

### Load-time cache

Measured on the board (a package of 21 presets: 9 NAM, 12 FIR): import 54.7 s -> 3.9 s; choosing a preset the first time is
unchanged (FIR about 0.5 s, of which 425-458 ms the filter design; NAM about 5.9 s, of which 5.3-5.8 s the calibration), again 57
ms (FIR) and 181 ms (NAM), the serial command's own round trip included. Not kept across a reset yet (the first choice of each
preset after boot pays it again).

### FIR amp design on the ESP32-P4

FIR amp design on the ESP32-P4 (`fir_amp_design.cpp`, board, per filter): it was 150 ms of iterative design (about 220 rounds of a
512-point FFT each way) and 60 ms of rate conversion, which recomputed about 10,000 double precision sines (software on the P4) at
every call. The conversion's grid (unit steps and band limit per bin) and the FFT twiddles are now computed once per rate and size
(same results): 13 ms (256 taps) and 25 ms (512). The design's transforms of real signals go through a 256-point complex FFT and a
split step (`RealFft`): 100 ms, rounding differences only (-70.6 and -70.9 dB against the reference, was -70.7 and -70.8). A
profile now takes about 240 ms instead of 425-458 (a cab knob, the output filter alone: about 125 ms, ASSUMED from these figures);
the package import 3.9 -> 2.7 s.

### NAM int16 engine

On the ESP32-P4 the PIE kernels (`platforms/esp32p4/main/wavenet_int16_pie.cpp`, 3 and 8 channels, registered in `app_main`)
measured on the emulator: Lite (3ch) about 40% and Standard-shape (8ch) about 61% of the budget in the engine probe, against about
59% / about 375% for float (see silicon below). `platforms/esp32p4/probes/wavenet_pie/run.sh` checks the PIE kernels against the
portable ones (must print 0 samples differ) and prints cycles; the same probe flashed on the board (`idf.py flash` in its folder)
is the check that counts, since the emulator differs from silicon (below). PIE load/store need 16-byte aligned buffers
(`AlignedI16`); avoid double and int64 per sample (no double FPU; 64-bit ops are soft). Precision on a real capture (an A2 amp +
cab model from TONE3000, its Lite submodel, the `di_pluck` fixture, host): int16 against float 32 dB SNR at a 0.03 peak, 40 dB at
0.1, 46 dB at 0.3, 35 dB at 1.0 (60 saturations). The same model on the float engine on the board (amp only, live, throw-away
build): 76% mean, 23-38 blocks over budget per 5 s absorbed by the DMA margin, 0 tx underruns, the package imported in 2.7 s
instead of 18 s (no int16 calibration); the hiss a player heard was the same on both, so it was not the int16 engine (see the
input noise in the live I2S paragraph).

### Planar layout

Board probe: 0 samples differ, Lite shape 330k -> 197k cycles per block (62% -> 37%). Live on the board (NAM A2-Lite + cab preset,
screen on): mean 66% (was 109%, and 159% before the UI fix), 0 tx underruns, a few blocks over budget per 5 s (worst 104-141%)
absorbed by the DMA margin. With srcmb's `sat` (below): 62% mean, worst 98-126%, 0 tx underruns.

### PIE on silicon

PIE on silicon (rev v3.2, measured with throw-away probes): the last operand of `esp.srcmb.s16.qacc` is its `sat` field (ESP32-P4
TRM v1.0, 4.7.2.331): 1 clamps the shifted value to int16, 0 keeps its low 16 bits; either way the QACC is shifted in place. The
kernels passed 0 and the emulator clamps regardless, so on the board a layer that left the int16 range flipped sign at full scale
(NAM Lite: 138 of 2560 probe samples wrong, up to 0.49); this was first read as a silicon fault and worked around with two more
srcmb and a select per extraction (`PIE_SAT16`). With `sat` = 1 the workaround is gone: bit-exact on the board with a hot input
(3035 clamps in the Lite shape), Lite planar 197k -> 179k cycles, Standard shape (8ch) 517k -> 470k (97% -> 88%). `vadd.s16` and
`vmul.s16` saturate. Cost per instruction is not one cycle there: a dependent load adds about 2 cycles, srcmb about 2.5, vmul.s16
about 2.9, a taken loop branch about 5. Board figures (probe, everything in internal RAM, before the planar layout and `sat`):
Lite shape (3ch) 329k cycles per 64-frame block (62%), Standard shape (8ch) 517k (97%); now Lite 179k (34%), Standard 470k (88%).

### L2 cache

L2 cache: it caches both the flash code and the PSRAM data. At 128 KiB the NAM history (about 110 KiB in PSRAM) evicted the code:
in the firmware the model took 419k cycles instead of the probe's 329k and slowed the rest of the block from 42k to 116k.
`sdkconfig.defaults` sets 256 KiB (128 KiB less internal RAM; minimum free internal heap over the whole `run_emu.sh` sequence on
the board: 167 KiB with the Ethernet link down, 73 KiB when the network phase runs a Jam session over a live link). Measured on
the board (p99 of a 64-frame block): `nam-lite-amp` 71% (was 107%), `nam-lite-cab` 96% (was 182%), 0 blocks over budget; LSTM and
FIR presets unchanged; paced run with live changes 82% (was 102%), with an MP3 playing 79% (was 158%). Both NAM presets are above
the 60% target: they fit, without margin for stages.

### NAM history in internal RAM

Board with a card and in a room (alone in it), live firmware, "AC30 Top Boost" (NAM A2-Lite, 2048-sample cab IR), no
guitar played. At rest: the Home screen untouched. Stress: the volume changed 10 times a second over the serial control, each a
redraw. Late blocks per 5 s; internal RAM: the minimum since boot over preset and mode changes.

| Build | Late, at rest | Late, stress | Worst block, stress | Mean at rest | Internal RAM minimum |
|---|---|---|---|---|---|
| Before | 16-17 | 152-174 | 163% | 62.6% | 28 KiB |
| L2 lines of 128 bytes | 7-9 | 84-98 | 145% | 62% | 27 KiB |
| + 36 KiB of fast memory | 1-2 | 50-57 | 133% | 61.3% | 0 |
| + model JSON in PSRAM, one document at a time | 2-4 | 37-56 | 131% | 60.4% | 14 KiB |
| + 62 KiB of fast memory, UDP ring in PSRAM | 0-4 | 19-28 | 121% | 59.2% | 0 |
| + serial stack and card trace in PSRAM, control stack 40 KB | 0-1 | 7-12 | 114% | 59.4% | 24 KiB |

Cause: a block reads about 40 KiB of history, 16 KiB of cabinet spectra and the code through the L2 cache; a redraw evicts them and
the misses cost up to a block. Parsing a NAM file took 28 KiB of internal RAM, twice at once. Also tried (another board, 64-byte
lines): the cabinet spectra in internal RAM too, 2-4 late under stress against about 10 with the histories alone, but 32 KiB
more of it: not kept. Mode changes still give 1 to 4 tx underruns each, as before. Not measured: with a guitar played, with other
members in the room (the UDP ring in PSRAM costs two copies through the cache per datagram).

### Code from PSRAM

Code from PSRAM (`CONFIG_SPIRAM_XIP_FROM_PSRAM`): the firmware is copied from the flash to PSRAM at boot (0.4 s, about 3 MB of
PSRAM) and runs from there. The flash is DIO at 80 MHz, so a code line missing from L2 cost far more than a PSRAM one, and a chain
whose PSRAM data evicts the code paid it at every block. Measured on the board (Marshall 1959 FIR profile + Reverb + TwoTap delay,
the guitar at rest): from flash 92.4% of a block, about 1,050 blocks over per 5 s, the amp alone slowed from 38.7% to 43%, the
reverb from 13% to 20.6% and the rest of the node from 9% to 16%; from PSRAM 68.4%, 0 over, each stage at its own cost. The screen
draws faster too (a few redraws, mean 85 -> 68 ms). Tried in the same session and dropped, as they gained nothing once the code
ran from PSRAM: the stages' code in IRAM, the FIR amp's taps and histories in internal RAM.

### FIR amp knobs

Measured at 48 kHz: a knob turned while playing ends within -82 dB of a model loaded with that setting (identical samples for the
EQ, the gate, DirectMix and the cab knobs), the largest step during a 12 dB Volume change is 0.8 of the wave's own.

### FIR amp kernel

Measured on the ESP32-P4 silicon (throw-away probe, 592 taps): one running sum 7.05 cycles per tap (multiply-add latency; PSRAM or
internal RAM made no difference), this kernel 1.97. Outputs differ from one running sum by rounding only (4e-7).

### FIR amp cost

Cost: 1093 multiply-accumulates per sample for the crunch fixture (the two FIR are 904 of them), host p50 7.4 us per 64-sample
block. Measured on the ESP32-P4 board (rev v3.2, 400 MHz, `p4bench` presets `fir-crunch`, `fir-lead`, `fir-clean`, synthetic
audio, no shield): p99 46-48% of a 64-frame block, mean 238-252k cycles, 0 blocks over budget; with one running sum per output it
was 102-105%. `estimateCost` (ASSUMED) still says 32%: below what the board measures.

The figures above are those of the first engine. Rewritten on 2026-12-20, measured on board 1 (rev v3.2, 400 MHz, the firmware's memory
setup, `probes/fir_amp`, the model alone, synthetic profiles, 48 kHz; mean cycles per block of 64 samples):

| Profile | Before | Now | Share of a block | Worst block |
|---|---|---|---|---|
| crunch | 195,948 | 74,276 | 36.7 -> 13.9% | 15.0% |
| lead (noise gate on) | 207,828 | 82,391 | 39.0 -> 15.4% | 16.5% |
| clean (Clarity, compressor, pick) | 201,216 | 94,282 | 37.7 -> 17.7% | 18.8% |
| direct (pick) | 181,180 | 79,035 | 34.0 -> 14.8% | 15.9% |

Blocks of 32 samples keep the direct filters: 36.7 -> 28.5% (crunch). Error against the reference model, on the board: -70.6 to -71.3 dB
(was -70.2 to -71.4). The whole firmware on the same board, live with a guitar and the
screen on, out of a room: Mars M45 Crunch 29.4 to 30.0% mean, worst block 43 to 59%, none late in 20 s; AC30 Top Boost (NAM and cab,
its model engine unchanged) 59 to 60% mean, worst 111%, 2 late in 20 s.

- Filters (312 and 592 taps): about 116k cycles at 1.97 per tap (computed), now 13.3k and 16.9k. A 128-point transform takes 3.7k each way, the
  products of 10 spectra 7.2k (PFFFT's own loop: 10.0k; `RealFft::multiplyAccumulateRing` sums in registers). The cabinet convolver
  uses it too (not measured there).
- Curve and low-passes: 50k cycles in C++ once the low-passes were a single step per sample, and still 47k after three ways to write
  it (four or eight values side by side, GCC's scheduling on or off): GCC spills and splits the groups. In assembly 541
  cycles per sample against 631 for the portable version in the same probe; they agree within 2.6e-6 for a peak of 2.9.
- Noise reduction (`NoiseReducerCore`, also the chain's own noise block): 7.0k cycles per block, about 10.2k before (the lead
  profile, part by part, less its shelf). Against the former code on a decaying note and noise (host): -132 dB at 48 kHz.
- The FPU, measured with runs of one instruction: one operation starts per cycle; a result is ready after 3 cycles for a product or a
  multiply-add, 4 for a sum, a minimum or a maximum, 2 for a load; a product with a subnormal operand takes 2 cycles.
- Why not int16 on the PIE unit, as for NAM: the filters need more than 16 bits in front of a high gain, so two passes over split
  samples, about 30 to 60k cycles for the two (ASSUMED, not built) against 30k for the transforms in float.

### FIR amp: resonance of the cab

Host, 2026-12-27, profiles trained outside the repository from NAM captures of complete rigs, a 10 s guitar recording not used for the
training, one run each. A Mesa Dual Rectifier through a closed 4x12 (V30): without the low cut the profile was 3 to 10 dB too loud under 85 Hz and
about 4 dB too quiet from 85 to 120 Hz, at every input level and on the training signal too. A loss weighted by third octaves did
not change it: the tables (one point per 86 Hz) cannot draw the bump. Error against the capture, through the C++ engine (rms over time
of the third-octave levels) and waveform error (Python copy of the engine):

| Rig | Without | Low cut trained with the profile |
|---|---|---|
| Recto, 4x12 V30 | 2.30 dB, ESR 0.24 | 1.76 dB, ESR 0.14 (119 Hz, Q 1.21) |
| Same, boosted | 2.65 dB, ESR 0.29 | 2.12 dB, ESR 0.26 (126 Hz, Q 1.11) |
| Orange OTR 120, 2x12 | 1.58 dB, ESR 0.06 | no use for it (the training moved it to 17 Hz) |

Cost on the P4: not measured. No listening test.

## Effect stages

### Noise reduction (the chain's noise block)

- Host (`test_dsp`, `test_guitar_chain`, 48 kHz, simulated): at full reduction a 50 Hz hum with its 3rd and 5th harmonics
  at -66 dBFS drops by more than 40 dB (117 dB: the low-pass takes it too), the 60 Hz setting does the same at 60 Hz, the
  treble of white noise at -70 dBFS drops by 37.6 dB, a 196 Hz note at -12 dBFS passes at 80 dB SNR. The NAM A2-Lite
  fixture amplifies noise at -70 dBFS by 23.2 dB (`followingGainDb`), the chain without an amp by 0.0 dB.
- Board A (live firmware, preset Marshall 1959 Drive from the card, a FIR profile whose own gate is 0.12, guitar
  plugged in and not played, input peak about -65 dBFS, RMS -72 dBFS): output peak at rest -63 dBFS with the reduction at
  its default 6, -51 dBFS with the noise block off (over three 5 s status lines each, on, off and on again). Audio core: 51.9%
  mean against 50.1%, so about 1.8% of the block for the reduction and the gain measurement. Not listened to yet; nothing
  measured while playing.
- Board A (playing): a NAM A2-Lite model (an AC30 Top Boost, 3 channels, from a package kept outside the
  repository) with a 4x12 IR. With the IR at 8192 samples (171 ms): 81-85% mean, 218-531 blocks over per 5 s and 11-61 tx
  underruns (crackles). Cut to 2048 samples (43 ms, a 256-sample fade; the energy left out is -34 dB): 68-70% mean, 25-85
  blocks over per 5 s, 0 tx underruns. Noise block off: 67% mean, 50-56 over: the reduction costs about 2% there, the blocks
  over come from the model and the cabinet.

### Synth sequencer

Host, simulated: a guitar recorded dry (power chords at 125 BPM, two takes) through the whole chain against the chords of a live
recording of the Map of the Problematique intro. Cost = sqrt(0.25 x the note's + 0.75 x the chords' mean squared difference in dB, 24 bands x 12 moments
of a step x 3 kinds of step) + 0.5 x the difference of how far the partials stand out + 0.15 and 0.35 x the error of the snap. On the second take:
7.56 for the settings found by ear (Big Fuzz, the stage at synth 100%, cutoff 8350 Hz, D4 Lead at gain 3.6), 7.16 for a fit started from them (on the
first take), 8.06 with Fat at 3 (the lows of the high steps go from -3.8 to -0.7 dB), 8.17 for a fit before a D3 Drive. Punch at 6: the 8 ms before
a step go from -0.5 to -1.5 dB under its middle after the amp. A first series of fits is void: the render tool applied the preset before the amp model
was installed, so the model ran with its own knobs. One guitar, one recording.

Board B without a card nor a room (live firmware, preset MOTP Synth: V4 Crunch FIR amp, EQ, reverb; guitar played, three 5 s status lines
each): audio core at 82.4% mean with everything, 66-68% without the stage, 69.5% without the reverb, 54% without either: about 16% for the stage and
13% for the reverb. 8-15 blocks over per 5 s with everything (23-31 in an earlier run with the guitar nearly silent, with 0 tx underruns), 1-6 without
one of the two. The pitch sequencer in a preset of the same shape (V4 Fuzz): 78% mean, 0-19 over.

The stage with Fat, Punch and Octaves (same board, Fat and Punch at 0, guitar played, four 5 s status lines each): synth sequencer, D4 Lead
FIR amp, EQ and reverb, 84-87% mean, worst block 139% once settled (165% right after the preset change), 21-57 blocks over per 5 s, one tx underrun in
the window of each preset change and none after. Not measured with a Big Fuzz before it (its 17.5% would not fit). The cost of the stage alone was not
measured again.

### Songs and sequence files

On the host, the whole node offline with a 264 s MP3 (160 kbit/s constant, 44.1 kHz) and its sequence of 2144 steps, a
held C2 in, a Big Fuzz-less high-gain FIR amp after the synth sequencer:

- Player: the place reported equals the frames heard over the whole file and after a jump to 100 s; 0 underruns.
- Steps read back from the output: 2105 of 2144 as written, 486 of 498 after the jump. Those listed were all steps at -12, where the
  direct voice covers the low one for this reading.
- Where the steps fall, by the change of spectrum around the grid (20 ms windows, bars 23 to 84): ours +3.8 ms, the guitar of the
  recording +4.6 ms, the backing track without the guitar +3.4 ms: within 1 ms of each other. With 30 ms windows: +3.5, +3.8, -0.3 ms.
- `song_sync.py` on that file: 125.022 BPM, the grid held within 5 ms over the file. The attacks alone put it 9 ms late, against the
  steps of the guitar: that constant is removed, and is ASSUMED for other songs.
- MP3 jumps: sample for sample the straight decode in three fixtures of constant bitrate (15 jumps).

Not measured: the cost of the MP3 decoder and of the card beside this chain on the P4, the timing on the board.

### Compressor

Host, 48 kHz, 64-frame blocks, synthetic tones (`test_stages`): two steady notes 24 dB apart come out 13.6 dB apart at
intensity 5 and 6.0 dB at 10; the pick over the sustain is 0.2 dB with the attack at 0 and 11.3 dB at 10 (intensity 7); a string that
decays by 26.1 dB over 2.5 s decays by 14.5 dB at intensity 8; a low E at full intensity and the fastest attack has -59.6 dB of
distortion. Not listened to yet.

Board without a card nor a room (live firmware, AC30 Top Boost: NAM A2-Lite and a 2048-sample cab IR, no guitar played): audio core
at 55.6% mean without it, 57.8% with it before the amp (the same at intensity 5 and 10), 55.6% again once bypassed: 2.2% of a block. Late
blocks: 0-1 per 5 s with and without.

### Treble booster

Circuit model (2026-12-22), host, 48 kHz, against ngspice on the same circuit with the pickup (`tests/fixtures/treble_booster/reference.py`), a plucked
110 Hz note over 0.1 s, the output's load on the pot (1%) taken out (`test_stages`):

| | 0.02 V | 0.4 V | 1 V, tone 0 | 0.2 V, bias 0 | 0.2 V, tone 8, bias 10 |
|---|---|---|---|---|---|
| Germanium | -56.6 dB | -56.1 | -43.0 | -55.9 | -53.1 |
| Silicon | -53.3 | -39.2 | -33.3 | -52.2 | -46.0 |

The equation solved to 1 uV gives -41.9 and -36.5 dB on the two worst: the rest is the place of the edges of a square wave. Newton steps per half sample: 1.00
to 1.72 on average, 6 at most. Gain at boost 10 of 100 Hz, 1 and 4 kHz, germanium: 23.3, 33.0 and 21.0 dB at tone 0; 8.2, 30.5 and 22.0 at tone 5; -7.4,
13.2 and 31.9 at tone 10. Strongest alias of a 2.5 kHz tone at boost 10: -69.9, -57.1 and -44.7 dB at levels 0.05, 0.3 and 1 (silicon -68.6, -67.7, -40.7).
Default settings, a note at a peak of 0.05, 0.1 and 0.25: 13.4, 12.5 and 9.3 dB louder (silicon 16.6, 17.5, 16.0). Not listened to.

Against real pedals (host, 2026-12-22): NAM captures from TONE3000 of a ThroBak Strange Master (tone 115589: levels given, germanium and silicon, two input
capacitors Hi and Lo, five marks of the boost, its bias knob at about 1:00). Made without a pickup, so compared on a solver of the same circuit with every part
free, not on the effect itself. Free: R2 (the bias), the source resistance, the input and output levels, one pot position per capture; the
schematic's other parts and the effect's transistors held. ESR on 5 s of guitar not used for the fit:

| | ESR, 12:00 to max | spectrum error over four levels | R2 |
|---|---|---|---|
| Germanium, Hi | 0.0027 to 0.0028 (five) | 3.7% | 129k |
| Germanium, Lo | 0.0046 (two) | 5.6% | 113k |
| Silicon, Hi | 0.0037 to 0.0054 (five) | 5.4% | 80k |
| Silicon, Lo | 0.0041, 0.0043 (two) | 5.7% | 77k |

- With C1, C2, R2, Re, the gain and the load all free: 0.0016 (germanium Hi), 0.0008 and 0.0013 (silicon Hi): the schematic's 5 nF, 10 nF and 3.9k are kept.
- The pot at 12:00, 1:00, 2:00, 3:00: 0.16, 0.36, 0.54, 0.77 of its track (germanium), 0.19, 0.39, 0.53, 0.79 (silicon). The usual audio taper: 0.16, 0.33, 0.50, 0.66.
- The levels given only fit as peak values (3 dB under what the format says). The silicon captures fit better with the input's polarity turned
  (0.003 against 0.14), as this maker's Fuzz Haze did; on the germanium ones both polarities do as well.
- A second pedal (tone 45843, "Rangemaster", three of six captures, no levels, so all parts free): 0.0043, 0.0042 and 0.015.
- Greuter Audio Boost V2 (31234): does not fit (0.21 to 0.27). It has a tone knob and lets the lows through: taken as another circuit.
- The former model, its knobs and the input level set at best: ESR 0.0029 on the germanium Hi at max (with boost at 2), 0.017 on the silicon one;
  spectrum error over the four levels 12.7 and 27.7%.

Cost on the P4 (`probes/stages` on the board): 7.4% of a block, worst block 8.0%; `tools/p4_cost.py` had predicted 7.3% (5.1% in the emulator alone).

Former model (until 2026-12-22; also the one of the cost tables below):

Host, 48 kHz, synthetic tones (`test_stages`): small-signal gain at boost 6 of -13.4 dB at 100 Hz and 13.6 dB at 4 kHz with Tone at
10, 12.7 and 17.2 dB with Tone at 0; a 1 kHz tone at -10 dBFS, boost 7, tone 5: second harmonic -21.1 dB, third -11.4 dB; a 2618 Hz tone at full
boost: -59.3 dB of aliasing. Not listened to yet.

Board without a card nor a room (live firmware, AC30 Top Boost, no guitar played, the panel not answering at boot, so nothing
drawn): audio core at 55.5% mean without it, 59.6% with it before the amp (the same at boost 6 and 10): 4.1% of a block; 61.8% with
the Compressor after it. Worst block 72.5%, no late block.

### Phaser 90

Circuit model (2026-12-22), host, 48 kHz, against ngspice on the same circuit (ideal op amps, the gates driven by the same triangle,
`tests/fixtures/phaser_90/reference.py`), a ringing chord of three notes over 0.3 s (`test_stages`): error -61.5 dB in the Script version,
-57.5 dB in the Block version at 0.3 V and -57.3 dB at 1 V (the JFETs bend it), -62.1 dB with the triangle's top 0.5 V lower. Over a sweep
at speed 4 with the default bias, a tone at full scale: 500 Hz from 0.3 down to -37.3 dB (Script) and from 2.4 down to -21.3 dB (Block);
1 kHz from 0.2 to -20.4 dB and from 2.7 to -4.1 dB (the feedback fills the upper notch there). Lower notch along half a sweep, bottom to
top in tenths: 64, 124, 184, 244, 303, 363, 423, 483, 543, 603, 663 Hz (the former model: 62, 79, 100, 126, 159, 202, 256, 323, 409,
518, 656 Hz). Not compared with the pedal, not listened to, not measured on the board.

Former model (until 2026-12-21: a triangle in octaves from a 150 Hz to a 1.6 kHz corner, feedback 0.35 around the four stages): a 500 Hz
tone from 0.0 down to -40.5 dB (Script) and from 2.1 down to -17.8 dB (Block), a 1 kHz tone from 0.0 to -48.2 and from 2.1 to -17.8 dB;
2.2% of a block on the board (below).

### Centaur

Host, 48 kHz, against ngspice on the whole circuit with the same diodes and op amp limits. Error is what is left once the constant
delay of the half-bands (about 1.7 samples) is taken out, over the first 100 ms of a plucked 110 Hz note (`test_stages`):

| Gain | Treble | Input peak factor | Error |
|---|---|---|---|
| 0 | 5 | 0.3 V | -57 dB |
| 4 | 5 | 0.3 V | -50 dB |
| 5 | 10 | 0.1 V | -45 dB |
| 10 | 5 | 1.0 V | -41 dB |

Gain is the position on the pot's track (x 10), not the knob. C7 is 180 nF on both sides (with 82 nF: -44 dB at gain 10).

With C7 at 82 nF, not measured again since: on 14 longer notes (gain 0 to 10, 0.05 to 1 V) the energy from 60 Hz to 4 kHz is within 0.21 dB of ngspice's. Tried first without the path from the
diodes through R15 and C11 to the gain pot: -2.0 to -2.8 dB between 1 and 4 kHz at gain 3 to 6, right at 0 and 10.
Aliasing at gain 10, strongest folded partial against the tone: 1 kHz -75 dB at 0.05 of full scale and -50 dB at 0.3; 2.5 kHz -47 and -36 dB; 4 kHz
-43 and -35 dB. It comes from the op amp's hard limit; four times the rate was not tried (nearly twice the cost). With C7 at
180 nF and the unequal swings below, 2.5 kHz gives -47 and -44 dB; the others were not measured again. Not listened to.

Against real pedals (host, 2026-12-20). A KTR from the pOD-set (Zenodo 15389653, CC BY-NC 4.0: its files are not in the repository), gain and
treble at 0, 2 ... 10, sweeps at three levels and music; a DIY clone from the ToneTwist AFx dataset, three settings with germanium
diodes and two with silicon. The volts at either pedal's input are not documented: fitted.

- Linear part (KTR, gain 0): within 0.4 dB from 125 Hz to 8 kHz at treble 2 to 6, about 1 dB at 8 and 10; at treble 0 the KTR is brighter
  (as our knob at 1). We are 1 dB low at 12.5 kHz and 4 to 5 dB at 18 kHz (ASSUMED: the trapezoidal rule at 48 kHz). The KTR also
  cuts below 26 Hz, maybe its re-amp box: left out.
- Gain pot: the position on the track (x 10) that matches each of the KTR's 36 settings. The recording robot did not leave the knob at the same
  place from one treble setting to the next (its play, ASSUMED): at 2, 4, 6, 8 it is at 0.3, 3.4, 6.6, 9.6 with the treble at 4 and 8, and
  at 1.5-2, 5-5.3, 7.8-8, 9.9 at 2, 6 and 10. Means: 1.1, 4.5, 7.4, 9.8. Clone: 1.5-2, 5, 7.5, 9.5 at 3, 5, 6, 9. `gainTrack` gives 0.8, 3.9, 7.5, 9.5
  at 2, 4, 6, 8. A first curve, set on the treble 4 column alone, was too low.
- C7: freeing one part at a time at gain 4 to 10, it explains the most. 202 nF leaves 0.3 dB on the KTR's fundamental at gain 10 (82 nF: 1.8)
  and 0.4 dB on its third harmonic (3.5). Every file of the clone fits better above 82 nF, best at 120 to 330. What is really
  different in the pedals is not known: R11, R12 or R16 moved alone help too, less.
- Error energy on two minutes of the KTR's music, not used for the fit (treble 4, our diodes, 0.14 V for a full scale of the file;
  S curve: the first one, set on this column):

| Gain knob | 0 | 2 | 4 | 6 | 8 | 10 |
|---|---|---|---|---|---|---|
| Linear knob, 82 nF (before) | 1.0% | 19.0% | 0.6% | 1.8% | 32.7% | 10.6% |
| S curve, 82 nF | 1.0% | 2.7% | 0.5% | 0.6% | 5.9% | 10.6% |
| S curve, 180 nF | 1.0% | 2.8% | 0.3% | 0.6% | 1.1% | 1.9% |

All 36 settings with the effect as it is (0.13 V), error in %, and with the pot put where the robot left it (the rest of the model unchanged;
positions found on the sweeps, error on the music):

| Gain knob | Treble 0 | 2 | 4 | 6 | 8 | 10 | Pot where it really was |
|---|---|---|---|---|---|---|---|
| 0 | 2.2 | 1.1 | 1.0 | 1.0 | 1.4 | 1.6 | 1.0 to 1.6 |
| 2 | 1.2 | 3.1 | 5.3 | 3.5 | 5.2 | 4.0 | 0.5 to 1.3 |
| 4 | 1.5 | 2.4 | 0.5 | 3.2 | 0.9 | 4.5 | 0.2 to 0.8 |
| 6 | 0.8 | 0.8 | 6.6 | 1.6 | 4.6 | 2.8 | 0.2 to 0.9 |
| 8 | 1.1 | 4.5 | 1.2 | 6.6 | 0.8 | 8.5 | 0.8 to 6.4 |
| 10 | 2.1 | 1.4 | 1.5 | 1.3 | 1.4 | 1.5 | 1.3 to 2.1 |

At 0.18 V the last row of the first table is 3.4% at gain 8 and 5.4% at 10. Not changed: the diodes (their voltage and the unknown input level make up for each other), the
treble pot (the clone's is darker than ours, the KTR's is not).

The KTR's second harmonic at full gain: -25 dB of the fundamental at 800 Hz on the loudest sweep, but only between 390 Hz and 4.4 kHz; 6 dB
lower between 800 Hz and 1.9 kHz; 12 dB lower never (-45 to -50 dB then, the same at gain 8). It is the gain stage's response reaching a
limit: its op amp meets one supply before the other. With our diodes and C7 at 180 nF +2.8 and -3.6 V (3 V each way before) give
the harmonic within 1 dB (rms) where it is strong, on both sweeps. The volts rest on our diodes and on the level fitted with them (0.13 V
for a full scale of the file; at 0.115 V: +2.5 and -3.2); which side is first is not known for sure (the dataset may
have turned the polarity) and is not heard. The dataset's music hardly reaches it: same error as in the table. The clone does not settle it
(germanium: no difference; silicon: a little better with equal sides). The -47 dB left on quiet notes is two diodes about 3% apart: left out.

### Chorus and tremolo

Host, 48 kHz (`test_stages`). Chorus: the copy of a 1 kHz tone moves by -41.0 to +40.0 cents at depth 10 and -20.4 to +20.1 at 5 (speed 6;
the same within half a cent at speed 10); on white noise at the default settings each side is 1.6 dB under the input (the copy's high cut takes part
of the treble) and the sides' correlation is 0.72. Tremolo: the gain goes from 0.40 to 1.00 at depth 6 with both waves, and the
square wave never steps by more than 0.006 a sample. Not listened to.

### Stereo spread

Set on a live guitar (2026-12-28, host): a concert recording where the guitar plays alone three times, so that its two sides are known not to come from a
separation. They arrive together (0 ms), the right one 5 to 8 dB louder from 1.3 to 3.2 kHz, the left one 2 to 3 dB louder around 400 Hz. Likeness of the two
sides (1 = the same) per octave, the recording's mean of three passages, against tones through the effect at Width 60, Tilt 75, Low cut 1200 Hz (`test_stages`):

| Octave from | 200 Hz | 400 | 800 | 1600 | 3200 |
|---|---|---|---|---|---|
| Recording | 0.78 | 0.75 | 0.47 | 0.47 | 0.17 |
| Effect | 0.93 | 0.74 | 0.51 | 0.37 | 0.23 |
| Effect, left against right | +1.1 dB | +0.8 | -2.5 | -5.2 | -7.8 |

The sum of the sides is the input within 1e-6. Tried and dropped: the ambience alone (a mix of 100% to come near these figures); different allpasses on each side (the
sum loses 0.6 dB and changes colour); 4 to 16 allpasses instead of 24 (the sides were then either alike or uneven from one third of an octave to the next).
P4: 2.84% of a block in the emulator (worst 3.00), 3.6% predicted by `tools/p4_cost.py`; not run on the board. Not listened to.

### Screamer and Super Drive

Host, 48 kHz (`test_stages`). Against ngspice on a plucked 110 Hz note, the half-bands' delay taken out: error of -56.7 dB at drive 0,
tone pot at 0.5, 0.3 V; -51.6 at 4, 0.5, 0.1 V; -49.6 at 6, 1, 0.3 V; -58.2 at 10, 0.2, 1 V (2 to 7 dB lower without the output's high-pass). Gain of a tone too soft to clip (drive 4, tone 5): 9.1 dB at
80 Hz, 22.8 at 720 Hz, 12.2 at 5 kHz (8.5 with the tone at 0, 24.9 at 10). Strongest alias of a 2.5 kHz tone at full drive: -52 dB at level 0.05,
-43 dB at 0.3. A 196 Hz note at the default settings comes out 0.6 dB lower at a peak of 0.25 of full scale, 6.4 dB louder at 0.05.

Screamer against a real pedal (host, 44.1 kHz, 2026-12-20): an Ibanez TS9 from the ToneTwist AFx dataset (its files are not in the repository),
guitar recorded at drive 5 and 10, tone and volume at 5. Error: what is left of the magnitude spectrum from 80 Hz to 8 kHz, in amplitude, on 16 s
not used for the fit; one output level for both files. The volts at the pedal's input are not documented: fitted (0.34 to 0.44 V for a full scale).

- As it is, only the two levels fitted: 2.4% at drive 5 and 2.9% at 10, every octave from 90 Hz within 0.3 dB.
- With the drive pot free: 0.19 of its track at 5 (ours, the square of the knob: 0.25), 2.1 and 2.3%. The tone comes out at 5.3.
- Twelve parts freed one at a time: at best 1.7 and 2.0%, with C3 or R8 6 to 7% higher, within a part's tolerance. Nothing was changed.
- Not covered: other positions of the tone and level, drive under 5. The TS9's output stage differs from the 808's: not in the model.

Screamer against a TS808 (host, 2026-12-22): 50 NAM captures from TONE3000 of one reissue of 2003 (tone 30104): drive 0 to 10 with the tone at 1, 2, 3
and 4, drive 0 to 5 at 5. No input level given: one fitted for all (0.45 V for a full scale). One capture (drive 8, tone 4) is unlike its
neighbours and fits nothing (0.46): left out. ESR on 5 s of guitar not used for the fit:

| The effect itself, every knob as marked | ESR median (worst) | spectrum error median (worst) |
|---|---|---|
| Before: linear tone pot, no high-pass at the output | 0.0116 (0.041) | 6.5% (9.4) |
| Now | 0.0012 (0.012) | 2.1% (8.7) |

- With one position fitted per mark: 0.0007 (0.0069). Drive 0 to 10: 0.02, 0.04, 0.06, 0.10, 0.15, 0.21, 0.28, 0.39, 0.72, 0.94, 1.0 of its track: the square of
  the knob gives 0.0009, an audio taper 0.0014.
- Tone at 1, 2, 3 and 5: 0.01, 0.05, 0.11 and 0.57 of its track; ours now 0.009, 0.05, 0.14 and 0.5 (exponent 2.5, the same towards 10: ASSUMED, no capture
  above 5). 4 fits at 0.80, a place where the tone hardly changes anything; those captures have the level at its maximum and stay the worst.
- The high-pass at 10 Hz alone (the coupling capacitors, and perhaps the recording chain): median from 0.0067 to 0.0008, worst from 0.042 to 0.0036 on eleven captures.
- Nineteen parts freed one at a time (before the high-pass): at best 4.1% instead of 4.4 over four levels, with C3 11% higher. Nothing was changed.

Super Drive, the same runs: -58.4, -54.4, -48.8 and -52.2 dB of error; 6.3 dB at 80 Hz, 23.7 at 720 Hz, 13.5 at 5 kHz (5.5 and 23.4 with the
tone at 0 and 10); aliases at -56 and -41 dB; second harmonic of a 440 Hz tone at 0.1, drive 6: -27.5 dB (none from the Screamer). Not
listened to. Cost on the board: below.

Super Drive against real pedals (host, 48 kHz, 2026-12-22): NAM A2 captures (TONE3000, 8-channel networks run by NAMCore; not in the repository) of two SD-1,
M by mcjano (drive 0, 2, 3.5, 5, 8, 10, tone 5) and J by jakkwiat (eight drive settings, tone about 1:00). Their input levels are not documented: fitted, 2.57 and
2.15 V peak for a full scale (J's captures of a RAT 2 gave 2.13 V). Spectrum error as for the Remy Drive; ESR: energy of the waveform's error over
the signal's, whole band, gain and delay taken out. Both on 10 s of guitar not used for the fit.

- Before, only drive, tone and levels fitted: 3.4% (M) and 2.5% (J) on the fitted sweeps and guitar. With M's knobs as marked: 3.4 to 10.8%, ESR 0.023 to 0.14.
- Nineteen parts freed one at a time: C3 (or R8, the same corner) helps on both, by the same factor (0.85 and 0.86); M's tone then comes out at 5.1 to 5.5 instead of
  6.0 (it is marked 5). The diodes' current helps J only, and makes up for the unknown input level: not changed.
- Drive pot, share of 1 Mohm: M 0.1, 9, 25, 41, 65 and 74% at its marks, J 0 to 62%: nearly linear, less at both ends.
- The spectrum was right and the waveform was not (ESR up to 0.065 on J, 0.12 on M): a first-order high-pass after the clipping was missing. J asks for 17 to 21 Hz, M for
  44 to 48 (ASSUMED its interface). Diodes turned the other way: far worse, so ours are the right way round.
- As built: M with its knobs as marked 1.8 to 4.6%, ESR 0.008 to 0.011. Drive and tone fitted: M 0.8 to 2.7%, ESR 0.004 to 0.007; J 1.2 to 1.9%, ESR 0.0001 to 0.0009.
- Not covered: the tone pot (fixed in both), the level pot (M's captures are at one loudness whatever the level, J does not say), the captures' own error (not given).
- The gains, aliases and errors against ngspice above are from before; now -58.1, -53.2, -46.2 and -52.1 dB of error, 9.1 dB at 80 Hz, 27.1 at 720 Hz, 17.5 at 5 kHz at
  drive 4, aliases at -57 and -42 dB, the default settings 0.1 dB quieter for a note at 0.25. The cost on the board was not measured again (one more state).

### Big Fuzz

Host, 48 kHz (`test_stages`). Against ngspice on a plucked 110 Hz note, the half-bands' delay taken out: error of -52.1 dB at sustain 0,
tone 5, 0.3 V; -45.3 at 5, 5, 0.1 V; -46.5 at 7, 2, 0.3 V. At 10, 10, 0.3 V the error is -19.4 dB (-26.8 with the 100 nF capacitors below):
only treble is left there, and the edges of the clipped wave, steeper with more gain, come a fraction of a sample off; four times the rate gives
-23.6 dB, a finer ngspice step changes nothing, and the levels of three bands from 40 Hz to 10 kHz are within 0.07 dB. A 196 Hz note that falls by
26.5 dB comes out falling by 1.8 dB (sustain 8). Gain of a soft tone at 800 Hz: 24.5, 16.5 and 20.4 dB with the tone at 0, 5 and 10. Strongest
alias of a 2.5 kHz tone at full sustain: -47 dB at level 0.05, -50 dB at 0.3. Default settings: 1.5 dB louder for a note at a peak of 0.25 of
full scale, 14.9 dB at 0.05. Not listened to.

Against real pedals: NAM captures of three of them on TONE3000 (tones 61106: 25 settings, 100353: 8, 2626: 11), the same guitar through each
capture and through the effect on the host, knobs as marked, one input level per pack (none says its own). ESR, the energy of the difference
of the waveforms once gain and delay are taken out, median and worst:

| C4 / C7 | 61106 | 100353 | 2626 |
|---|---|---|---|
| 100 / 100 nF (schematic) | 0.441 / 0.721 | 0.254 / 0.442 | 0.110 / 0.234 |
| 220 / 470 nF | 0.124 / 0.304 | 0.025 / 0.051 | 0.013 / 0.075 |
| 470 / 470 nF (kept) | 0.081 / 0.143 | 0.043 / 0.120 | 0.014 / 0.074 |
| 1 / 1 uF | 0.040 / 0.075 | 0.086 / 0.203 | 0.021 / 0.076 |

The three pedals do not have the same parts: 61106 fits 1 uF, the others less. With the knobs fitted on 3 to 5 settings of each: 0.056 to 0.179,
0.005 to 0.051 and 0.000 to 0.008. Freed one at a time, C7, C4 and the resistor after C7 were the parts that helped on both of the first two packs.
Other laws for the sustain and tone pots gained nothing consistent: linear kept. The volume pot was not compared.

Cost on the board (same setup as below): the first version took 37.5% of a block (92.9% with the AC30, 0-2 late blocks per 5 s), the same at any sustain.
One Newton step instead of two, no division by a constant and the cubic pieces of the tables computed beforehand: 17.5%, the same precision.
The tables alone took the Screamer from 7.8 to 6.9%.

### Round Fuzz

Host, 48 kHz (`test_stages`). Against ngspice on a plucked 110 Hz note (pickup included; computed at 384 kHz and filtered down to 48, since
sampling the square wave as it is moves its edges by up to half a sample), germanium then silicon: -40.4 and -40.0 dB at fuzz 0, 0.1 V; -43.0
and -44.3 dB at fuzz 6, 0.05 V; -28.7 and -24.9 dB at fuzz 10, 0.3 V, where the output is a square wave and the error is the place of its
edges. Before the parts below changed, the levels of three bands from 40 Hz to 10 kHz were within 0.25 dB, the junction capacitances given to ngspice
(10 and 2 pF, it does not converge without) did not count, and a half sample took 1.3 to 1.8 Newton steps on average. Gain of a soft
220 Hz: 15 dB at fuzz 0, 41 to 43 dB at fuzz 10. Strongest alias of a 2.5 kHz tone at full fuzz: -31 to -38 dB. Default settings, a note at a
peak of 0.25 of full scale and at 0.05: 0.2 and 13 dB louder with germanium, 3 and 15.5 dB with silicon. Not listened to.

Bias (R3), against ngspice at fuzz 6, 0.05 V: germanium -47.1 dB at 0 and -41.5 at 10, silicon -43.0 and -35.3. Jumping from one end to the other under a
110 Hz tone, the largest step between two samples is 0.011 (0.010 with the bias still) and 0.044 (0.040). On the host a bias that never stops moving costs up
to a quarter more than a still one; not measured on the board. The state is 63 KB.

Against real pedals (host, 2026-12-22): NAM captures from TONE3000 that say their input level: two silicon clones by the same builder (tones 29347,
"S", and 29887 with BC109C, "B", fuzz not marked) and a germanium one with AC128 and a bias knob (96791, "G", nine captures, four used). They were made without a
pickup, so the comparison ran on a solver of the same circuit with every part free (-64 to -69 dB from ngspice but for the square waves), not on the effect
itself. Fuzz fitted per capture, source resistance and output load per pack, R3 per capture on G (its bias knob). ESR on 5 s of guitar not used for the fit:

| C1, silicon R3 | S (lowest, highest) | B (lowest, highest) | G (fuzz 6.5, 7, 9, 10) |
|---|---|---|---|
| 2.2 uF, 8.2k (schematic) | 0.085, 0.100 | 0.179, 0.398 | 0.043, 0.033, 0.202, 0.285 |
| 1 uF, 8.2k | 0.058, 0.070 | 0.141, 0.382 | 0.025, 0.016, 0.179, 0.270 |
| 2.2 uF, 5.6k | 0.053, 0.063 | 0.245, 0.282 | |
| 1 uF, 5.6k (kept) | 0.016, 0.019 | 0.193, 0.268 | |

- With 8.2k the silicon pair clips on one side first (second harmonic -9 dB, third -26 on a 60 mV tone); the real ones clip on both (-15 and -12). R3 fitted
  alone gives 4.9k on S and 5.7k on B, and 5.9 to 6.3k with four other parts free.
- G with one set of parts for its four captures (fuzz pot x1.7, C1 1.2 uF, C3 11 uF): 0.003, 0.004, 0.008 and 0.016, so the circuit is right up to full fuzz.
- Checked on a pedal not used to choose the parts: ThroBak Fuzz Haze (114690, a replica of the germanium original, no bias knob, input level given; fuzz at 10:00,
  12:00, 2:00 and max). Its captures are upside down: with the input's polarity turned too, R3 fitted at 13k and C1 at 1 uF, 0.010, 0.015, 0.019 and 0.026
  (2.2 uF: 0.018 to 0.046; R3 at 8.2k: 0.050 to 0.089; polarity not turned: 0.55 to 0.70). Its fuzz pot fits at 0.98 kohm, and 2k gives 0.11 to 0.22: 1k kept.
- Fuzz fitted on G: 0.56 to 0.65 for 6.5, 0.84 to 0.90 for 9, 0.94 to 0.97 for 10: linear kept.
- The germanium R3 is not one value: 13k on the Haze, about 15k on a homemade one (93697, two captures, 0.14 and 0.21), 7.5 to 8.2k on a Dunlop JDF2 (46529, one capture,
  no level, 0.06), and G has a knob for it. The schematic's 8.2k is kept.
- A Dunlop JHF1 (46528, silicon, one capture, no level given), its polarity turned: spectrum error 29% with the schematic's parts, 13% with C1 1 uF and R3 5.6k, but an
  ESR of 0.29 at best. Not explained: that, and B at high fuzz. The Dunlop FFM6 (100225) does not fit (0.54 to 0.83, polarity not turned): taken as another circuit.

Cost on the board (AC30, no guitar, no late block): 11.7% of a block at rest. It grows with the signal (more Newton steps on the edges), so it
was also measured behind a Screamer with every knob at 10, noise reduction off and the trim at +12 dB, which turns the input's own noise into a loud one
(60.5% without the Round Fuzz): germanium 13.3, 14.8 and 16.9% at fuzz 0, 5 and 10; silicon 11.9, 13.2 and 16.4%. Worst block 87.7%.

### Remy Drive

Host, 48 kHz (`test_stages`). Against ngspice on a plucked 110 Hz note, the half-bands' delay taken out (distortion, filter, volts): -59.1 dB of
error at 0, 0, 0.3; -50.8 at 3, 3, 0.05; -48.3 at 6, 5, 0.3; -41.0 at 10, 2, 0.3; -47.0 at 10, 8, 1.0. Leaving out the 1 nF at the input and the 1 Mohm
behind the filter cost 4 and 6% of the level (-27 and -24 dB of error). One Newton step instead of two, in the op amp or the diodes: the same within 0.1 dB.
Gain of a soft tone at distortion 5, filter 0: 34.5 dB at 100 Hz, 50.6 at 1 kHz, 43.3 at 5 kHz (22.9 with the filter at 10); at distortion 10: 60.7 at
1 kHz, 43.1 at 5 kHz, the op amp's limit. Strongest alias of a 2.5 kHz tone, filter open, full distortion: -40.6 dB at level 0.05, -35.5 dB at 0.3. Default
settings: 0.1 dB louder for a note at a peak of 0.25 of full scale, 12.1 dB at 0.05. Not listened to.
Cost on the board: 9.5% of a block at distortion 10, 9.0% at 5 (next table).

Remy Drive against real pedals (host, 48 kHz, 2026-12-22): NAM A2 captures (TONE3000, their 8-channel networks run by NAMCore; not in the repository) of two RAT 2,
A by OutmodedElectronics (20 settings, distortion 7:30 to 12:00, 11.5 dBu for a full scale both ways) and B by jakkwiat (7 x 7 positions, level not
documented: fitted, 2.13 V peak for a full scale). Fitted on sweeps and guitar, both knobs free for each file. Error: what is left of the magnitude spectrum
from 60 Hz to 10 kHz, in amplitude, on 10 s of guitar not used for the fit. A's captures are themselves 3.8 to 6.9% from their pedal (their training's figure).

- Before (3.5 V each way): 2 to 13% on A, 2 to 21% on B, growing with the distortion. Fundamental and third harmonic were right on steady notes of three
  settings of A (mostly within 0.7 dB), but the second harmonic is at -17 to -20 dB on the pedal at high gain and was at -50 to -60 dB here.
- Fifteen parts and op amp figures freed one at a time: none helps (10.6% on five files of A). The swing towards one supply alone: 5.6%. A gives +4.05 and
  -3.5 V, B +4.4 and -3.5; the waveform of A says which side. +4.2 V is kept.
- Pots, share of the track. Distortion: A 0.5-0.8, 4.0, 7.9 and 12% at 7:30, 9:00, 10:30, 12:00; B 0.6, 6.7, 13, 20, 50, 79 and 100% at its seven positions
  (ASSUMED evenly spaced). Filter: A 14, 18, 29, 42 and 61% at 12:00, 1:00, 1:30, 2:00, 3:00; B 3, 7, 13, 16, 34, 56 and 79%. The square of the knob gave 25% in the middle.
- With both changes, as built: 1.8 to 4.9% on A, 1.9 to 9.6% on B (most at full distortion with the filter open).
- Not known: which op amp these two have (LM308 or OP07). The volume pot was not swept. The figures against ngspice and the gains above are from before;
  now -59.1 to -43.5 dB of error in the same five runs, 45.9 dB for a soft 1 kHz tone at distortion 5, the default settings 0.4 dB quieter at a peak of 0.25.
  The cost on the board was not measured again.

### Metal 2

Host, 48 kHz (`test_stages`). Against ngspice at small signals, eight settings: within 0.7 dB from 30 Hz to 8 kHz, 0.9 dB at 12 kHz (before the last change of the
coupling, 5 to 6.5 Hz). On a plucked 110 Hz note, the half-bands' delay taken out (distortion, volts): -27 dB of error at 0, 0.1; -28 at 2, 0.1; -27 at 3, 0.05;
-23 at 5, 0.3; -21 at 8, 0.3. At distortion 0 nearly all of it is under 60 Hz (the slow return after an asymmetrical clipping); at high gain it is above 1.5 kHz, the
edges of the clipped wave. Low +-19 dB at 105 Hz, High +-18 dB at 8 kHz, Mid +-15 dB at 240 Hz and 4.8 kHz. Strongest alias of a 2.5 kHz tone at full
distortion: -40 dB at level 0.05, -31 dB at 0.3 (more than the Remy Drive's -35). Default settings: 0.4 dB louder for a note at a peak of 0.25 of full scale,
13.7 dB at 0.05. Not listened to. Cost: 6.4% of a block in the emulator at rest, 9.1% predicted for the board; not measured there.

Against real pedals (host, 2026-12-25): NAM A2 captures (TONE3000, not in the repository), A by drprophecystudio (tone 64957, a pedal of 1992, 17 settings) and B by
stomptones (tone 45204, 15 settings, knobs named by the clock: LL low, LF high, HL mid frequency, HF mid, ASSUMED from the fits). Neither gives its input
level: one per pack was fitted (0.4 and 0.1 V peak for a full scale). ESR on guitar, energy of the error over the signal's, gain and delay taken out.

- Op amps at +-3.5 V, pack A with a common equalizer fitted per group of captures: ESR 0.038 on average; +4.0 and -3.3 V: 0.014 (0.025 to 0.033 at full
  distortion instead of 0.065 to 0.11); the other way round: 0.087.
- Parts: eight changed by 15 to 18% either way with the equalizer fixed, then sixteen cases left free with it at noon: none helps much (spectrum error 7.8% to
  6.3% at best, by two parts together). Not changed.
- As built, every knob as marked, 8 s of guitar: A median 0.048, worst 0.12; B median 0.022, worst 0.35. Two captures of B are far off (0.35 and 0.26); one of
  them falls to 0.003 with other knob positions, so its name is probably wrong. A linear mid frequency pot gave 0.12 and 0.14 (medians).
- The tracks were set on these same captures and the same guitar: there is no independent check. The level pot was not measured.

### Morning Drive

Host, 48 kHz (`test_stages`). Against ngspice on a plucked 110 Hz note, the half-bands' delay taken out, seven settings of the knobs and switches: -44 to -62 dB of
error. A second Newton step gives -52 to -65 dB, the same aliases and 1.8% of a block more: dropped. Two steps from the first version's starting point (the nearer end of the
curve) gave -30 dB. Strongest alias of a 2.5 kHz tone at full drive: -45 dB at level 0.05, -42 dB at 0.3; -36 and -35 dB with the high gain. Default settings: 1.4 dB
louder for a note at a peak of 0.25 of full scale, 5.2 dB at 0.05. Not listened to. Cost: 5.4% of a block in the emulator, 8.2% predicted for the board; not measured there.

Against real pedals (host, 2026-12-26): NAM A2 captures (TONE3000, not in the repository) of the fourth version: A by deadsignallab (tone 109266, the same circuit in
a double pedal, 11 settings, input and output levels given in dBu), B by supplanter64 (85986, 14), C by danielnguyen (87373, 8), D by ethanmh (57368, 8).

- Soft responses of the normal mode (40 Hz to 9 kHz, 17 captures of A, B and C, knobs free around their marks): the schematic of the third version 0.82 dB rms, ten parts left
  free 0.17 dB, with the knobs back on their marks; standard values (R3 10k without the branch beside it, R5 12k, C8 6.8n, C7 2.2n) 0.19 dB. C7 is 2.7n in the end (waveforms).
- The gain switch, same pedal and same knobs (B and C): +8.3 dB and a first-order high-pass at 94 Hz at any drive and tone. Where it clips: gain before the diodes and
  6.8k kept, ESR 0.030; gain after them into a ceiling, 0.023; gain before, 400 ohm, high-pass after, 0.018; gains on both sides with four free figures, 0.015
  (not kept: nothing in the circuit is known to do it).
- The third version's JFET at the end, on A: worse at full drive (ESR 0.036, 0.027 without it), the same elsewhere.
- As built, every knob as marked, 8.5 s of guitar, ESR (gain and delay taken out; the input level is known for A, fitted once per pack for the others): normal mode A median 0.003,
  worst 0.012; B 0.006, 0.011; C 0.006, 0.023. High gain A 0.018, 0.029; B 0.010, 0.016; C 0.007, 0.033.
- D does not follow: median 0.06 as marked, whatever the input level; 0.015 to 0.032 with drives 0.1 to 0.35 higher than marked. Not explained.
- High cut against captures of a simulation of the third version (tone 2805): within 1.5 dB up to 5 kHz at low drive. No capture of a real pedal has it.
- The parts were set on A, B and C with the same guitar and sweeps: there is no independent check but D, which disagrees.

### Remy Drive and the delays with their tempo and width, on the board

Board B (screen, shield and a live input connected, no room), AC30 preset with one stage at `pre.1`, mean of the last two 5 s windows. The
difference with the preset alone (60.1%; 55.5% on board 1, where the earlier stages were measured, so compare the costs rather than the totals):

| Stage | Mean | Cost |
|---|---|---|
| Screamer (measured again, 6.9% on board 1) | 66.9% | 6.8% |
| Remy Drive, distortion 5 / 10 | 69.1 / 69.6% | 9.0 / 9.5% |
| Single delay, width 0 / 100% | 66.9 / 69.5% | 6.8 / 9.4% |
| Dual delay, width 0 / 100% | 69.1 / 70.4% | 9.0 / 10.3% |
| Crystal delay | 74.4% | 14.3% |

Late blocks in every run, 2 to 9 per 5 s with the AC30 preset alone, up to 29 with the Crystal; most of them while the screen was drawing (the live input keeps it
moving). None on the Marshall 1959 Drive preset (a FIR amp, 52.8%) afterwards. TwoTap, Serial and Rhythm were not measured again.

### Equalizer

Host, 48 kHz, synthetic tones (`test_stages`): each band within 0.03 dB of its gain where it stands, under 0.1 dB of it away from it,
cuts at -3.0 dB on their frequency; with every knob jumping from one end to the other five times a second on a 196 Hz tone at -14 dBFS, what
passes above 6 kHz stays under -65 dBFS (-41 dBFS before the coefficients moved at each sample). Not listened to. Cost on the board: below.

### The later stages, on the board

Board without a card nor a room (live firmware, AC30 Top Boost, no guitar played, no screen plugged in), each alone before the amp with
its default settings, four 5 s status lines that agree within 0.1%. No late block in any of them.

| Stage | Audio core, mean | Worst block | Cost |
|---|---|---|---|
| none | 55.5% | 63.3% | |
| Tremolo | 56.3% | 67.0% | 0.8% |
| Phaser 90 | 57.7% | 67.0% | 2.2% |
| Chorus | 58.5% | 68.3% | 3.0% |
| Centaur | 62.9% | 71.4% | 7.4% |
| Equalizer, flat | 56.6% | 65.7% | 1.1% |
| Equalizer, three bands and two cuts | 58.5% | 67.0% | 3.0% |
| Screamer, Super Drive (first version) | 63.3% | 72.1% | 7.8% |
| Screamer | 62.3% | 69.6% | 6.9% |
| Big Fuzz | 72.9% | 82.9% | 17.5% |
| Round Fuzz, at rest (up to 16.9% on loud noise) | 67.2% | 76.1% | 11.7% |

### Pitch: quality and latency

Measured (host, 48 kHz, 64-frame blocks, `test_stages`): a pure tone lands within 0.017 cent with -67 to -120 dB elsewhere, also
at -70 dBFS; a steady E2+B2 fifth has -55.0 to -57.8 dB outside its partials (1.2 % + 3 Hz bands) and a six-string E major -35.8
to -39.5 dB, from an octave down to an octave up; a note after a pause comes out after 0.4 to 2.1 ms whatever the length of the
pause, a hard attack over a ringing note after 0.7 to 8.6 ms; a ringing note is one period plus 0.1 to 0.2 ms late at every
interval (E2 12.2 to 12.3 ms, G3 5.2 to 5.3 ms). The tracker is within 1.1 samples of the period, has the note 21 ms after a pick
attack over a ringing one and 8 to 16 ms after a 20 ms slur. The dry path has no latency.

### Pitch: cost

Cost on the host (Apple silicon, one voice on 10 s of recorded DI guitar at 44.1 kHz, 1451 us blocks, throw-away harness): median
1.9 to 2.1 us, p99 3.1 to 4.0 us, worst 13 to 20 us; with a search at every jump it was median 0.5 us, p99 25 to 32 us, worst 49
to 126 us. At 48 kHz a voice holds a 4096-sample delay line and two match windows (20 KB), the tracker 5 KB. - ESP32-P4 emulator
(400 MHz as modelled, 533k cycles per 64-frame block, about one cycle per instruction: not silicon timing; a throw-away harness,
not `run_emu.sh`; 0.5 s decaying E2, G3, A5 and E2+B2): the stage with one voice takes 10.1 to 11.6% of the block on average and
15.4% at worst; with two voices 12.5 to 16.2% on average, p99 15.6 to 23.1%, 23.1% at worst once it runs and 28.5% in its very
first block (both voices jump twice into the empty line). On their own: the tracker 6.5% on E2, 4.2% on G3, 2.3% on A5 on average
(a measurement ends early on a short period) and 7.2% at worst; a voice 2.1% at unison and 2.9% an octave up between jumps; a jump
about 4.7%. With a search of every period at every jump the same emulator gave 11.8% without a jump and 111% with one. What it
took: the search spread over blocks and shared, windows copied out of the ring before the dot products (12 cycles per term in the
ring, 3.75 on a plain array with four running sums), and no 64-bit to float conversion nor division per sample in the read (531 to
196 cycles per sample at unison). Not measured on silicon; the stages are not in the P4 build yet.

### Pitch sequencer

Measured (host, `test_stages`): steps land on the tempo at any block size, unison (when mixed) and mix 0 are transparent to 1e-5,
no allocation. Clicks: the shifter's input low-pass followed the ratio and rang at every step change (heard a few ms later through
the delay line); the sequencer now sets it once for its highest step (`PitchShifter::setFilterFloor`), and fully wet it keeps the
shifted signal on unison steps instead of switching to the dry one. On a sustained E3 through the Map of the Problematique pattern
at 124 BPM the largest second difference fell from 0.22 to 0.0027 (a clean tone: 0.00037; the test bounds it at 0.006). Missing
octaves: a fade sized for the step before (at unison the head does not move, so it lasts 100 ms) kept the head from jumping and it
ran into the write head, playing the note unshifted; each step now restarts the head next to the write head with the shortest fade
(`PitchShifter::restart`). On a recorded DI (drop C, 30 s, 247 played steps) the steps heard at another interval than their own
fell from 22 to 6 (the 6 are pick attacks inside a step, which the spectral check cannot tell), and the worst delay of a -12 step
from 54 to 17 ms; `test_stages` checks every octave step of the pattern on a sustained 66 Hz note. Not measured on the ESP32-P4
(one pitch voice: see the pitch figures).

### Delays

With the tempo and the width (host, `test_stages`): the notes fall on their times (within 24 samples), up to 2 s; at width 100% nothing of an
echo is on the other side; at width 0 both sides are the one-channel output sample for sample. On the P4: the next table; the other
figures below are from before.

Crystal (same test): a 400 Hz note at +12 st comes back at 800 Hz, 38 dB above what is left at 400; with 70% of feedback 1600 Hz is 4 dB under
it and 3200 Hz 8 dB. Backwards: a note that dies away is at 0.48 before the loudest moment of its echo and under 0.001 after it. Not listened to.

Measured (host, Apple silicon, 64-frame blocks): about 0.7-0.8 us mean per block plain and 1.0-1.3 us with modulation, flutter,
grit, ducking and reverse on, p99 under 1.4 us per 1333 us block. On the board 5.4 to 7.8% of a block (see the table of stage
costs); `estimateStageCost` is ASSUMED. Per-block cost does not depend on the delay time.

### Fuzz Maker

Measured (host, Apple silicon, 64-frame blocks, `FuzzMakerEffect` alone, 220 Hz tone at 0.02 to 0.4, all drive and stab settings
tried): mean 33-46 us per 1333 us block (about 2.6%), worst 154 us (11.5%), no solver failure. ESP32-P4 emulator figures come from
the fuzz-maker project, not from this repository (400 MHz as modelled, about one cycle per instruction: not silicon timing): 95
to 114 % of a block on average and 185 % worst for the committed solver, so the stage does NOT fit one core of the P4 yet and
`estimateCost` (ASSUMED 9000 cycles per sample) says so; its uncommitted "light" solver mode was not taken. Not run on the P4
firmware or the board. About 31 KB of state.

Against a real pedal (host; 21 NAM captures of one unbuffered Fuzz Factory from TONE3000, four guitar volumes simulated by the
author's box; Gate, Comp and Stab "off", which is 0, 10 and 9.5 to 10 on our knobs). Nothing was changed in the stage. 8 of the
captures were fitted (C1, Comp, Stab, each drive mark, the source of each guitar volume, an output high-pass), ESR on another passage:

| Guitar volume | C1 100 nF (the stage) | C1 fitted: 29 nF |
|---|---|---|
| 1 to 3 (3 captures) | 0.005 to 0.033 | 0.002 to 0.006 |
| 4 (2) | 0.06 to 0.20 | 0.024 to 0.041 |
| full (3) | 0.51 | 0.13 to 0.23 |

- The light engine of the P4 gives the same ESR as the full solver (within 0.01), at the same settings.
- The captures' own validation ESR is 0.004 to 0.032: full volume is not explained by them. A pickup's inductance helps a little; a
  collector resistor of Q1 of 40 to 80 kohm instead of 10 brings it to 0.03 to 0.08, but no schematic found has it (Aion's Flare: 10 kohm, 100 nF).
- C1 at 29 to 33 nF comes back in most fits, but both schematics say 100 nF and the fuzz-maker project found 99.6 from the
  self-oscillations of a pedal in a video: another version of the pedal, or a stand-in for something else. The 100 nF fits put the lowest drive mark at 0 and may not be the best ones.
- Other captures, one fit per capture (knobs within a unit or two of their marks, up to 5 off at worst; 400 starts), median ESR at 100 and 33 nF:
  another ZVEX (4 captures) 0.22 and 0.31, 100 nF better on all four; a Vexter (4 of its 15) 0.52 and 0.27, 33 nF better on all four. The
  unbuffered pedal's author also has a buffered pack (8 of 26 fitted together): 0.25 and 0.14. So two versions of the pedal, probably; not
  confirmed by a schematic. These gated settings are captured less well (the Vexter's own validation ESR is 0.05 to 0.2) and the fits stay
  rough: they rank the two values, they do not validate Gate, Comp and Stab. A home-made clone (6 captures) could not be fitted (0.85 to 0.89).
- C1 sets the pitch of the self-oscillation, which is what the 99.6 nF was found from: at 33 nF it goes up by 17 to 18.5 semitones at most
  settings (54 tried, about 43 oscillate). So C1 stays at 100 nF.
- Tracks of the pots (2026-12-22): the drive's exponent was 2.22 (set on the video); the marked drives of the unbuffered pedal (9 captures, C1
  fitted) want 0.85, and the video alone, left free, gave 1.02 in one of two runs (1.8 in the other, a little worse): it is now 1, the linear pot
  of both schematics. Captures at the marked drives, worst ESR 0.26 -> 0.21, median unchanged (0.037). Stab and Gate set again on the video's 13
  marks (11 pitches, 2 silences), on the P4's engine, Volume 3.1 and 8: median 3.2 -> 2.1 semitones, silences right 25 of 26 -> 26 of 26,
  the default setting still at 787 Hz (797 in the video). Worse than before: 1500 Hz comes out at 2400 (2087), 630 at 400 (462).
- Light engine at high drive (2026-12-22, whistling after a knock, no note): from drive 9.5 some steps did not converge even as substeps and gave
  spikes (swing 20 V against 2.0 V for the full solver). With the last transistor slowed from drive 8.5 (capacitance x2, x1.5 more in the
  substeps): settings with spikes 34 -> 1 of 240 (host). Slowed everywhere (x3) the default whistle fell by 3 to 6 semitones: dropped. On the
  board, FIR amp lead preset, no guitar, late blocks per 5 s: drive 10 404-409 -> 8-22, drive 8 8-22 -> 21-27, drive 9 95 (not
  measured before), default 1-3 both. Known: with Comp at 0 and Volume at 10 a few samples still go past the full solver, within the supply.
- The input's polarity cannot be told from steady tones (a sine turned over is the same sine later), only from a guitar.

### Reverb and Ambience

Measured (host, 48 kHz, `test_stages`): the decay within 4% from 0.5 to 8 s, 17 s for 20 s; nothing before the pre-delay; mix 0
transparent; no allocation. Cost on the host (Apple silicon, 64-frame stereo blocks, throw-away harness): Reverb mean 1.8 us,
Ambience 2.4 us per 1333 us block. State 125 KB (Reverb) and 90 KB (Ambience). Not built: freeze, plate or shimmer models.

### Reverb loop in chunks

On the P4 (an in-order core: a dependent float result waits 4 to 7 cycles, a taken branch about 5) the lines side by side give the
FPU independent work: board probe, warm cache, 1,337 -> 830 cycles per sample (16.0% -> 10.0% of a 64-frame block); the same
chunks with one line at a time gave 1,107.

### Spring reverb

Measured (host, 48 kHz, `test_stages`): at 0.95 fC an echo arrives more than 20 ms after its lows; the echo period follows Size
within 8%; the low-band decay within 25%; noise at full mix comes out within 2 dB of the input on each side from 0.5 to 6 s; L/R
correlation 0.06; mix 0 transparent; no allocation. The spectrogram of the impulse response (throw-away harness) has the shape of
the paper's figure 9(b). A one-channel output is the mean of the two springs, about 3 dB under one side. Known: the crossover
leaves the small notch at fC/2 that the paper describes. - Cost: host (Apple silicon, 64-frame stereo blocks, throw-away harness)
mean 5.2 us, p99 6.6 us per 1333 us block, about three times the Reverb. ESP32-P4: 17.8% of a block measured (see the table
below); `estimateCost` (ASSUMED) gives about 220 multiply-adds per sample, 6% by the cost model. The three full-rate order 8
low-passes (60) and the Chf chain (48) are the largest parts. State about 20 KB.

### Stereo room streams

It was mono in Guitar, and a device room's slots were mono too: AoO's sink keeps the channels it has and drops the others without
a word, so a song played into the line input of Audio mode lost its right side at the receiver (a band's second guitar, panned
right, was gone). A slot now has two channels and a mono stream (an older node, a one-channel line input) is copied to both
(`AooSession`, from AoO's format event), so it sits in the middle (`test_aoo_session`). The cost: twice the PCM on the wire, about
2.3 Mbit/s of audio per stream at 24 bits (plus about 0.4 of headers), and twice each slot's jitter buffer memory; the packet
count does not change.

### Stages on the board

Cost of each stage (rev v3.2, code from PSRAM, after the Marshall 1959 FIR profile, the guitar at rest, the time of its slot in the
chain, % of a 64-frame block). The pitch stages cost more while notes are played (a jump per period).

| Stage | % of a block |
| --- | --- |
| Pitch | 6.7 |
| Pitch sequencer | 6.3 |
| Single delay | 5.4 |
| Dual delay | 7.7 |
| TwoTap delay | 6.1 |
| Serial TwoTap delay | 7.8 |
| Rhythm delay | 7.5 |
| Reverb | 11.7 |
| Ambience | 18.5 |
| Spring | 17.8 |

Pitch sequencer (silicon, synthetic 220 Hz input, 384 blocks, i.e. about 4 of the 16 steps): alone on the chain 23.0% p99 of a
64-frame block (the bare chain 8.7%), so about 10% on average and 15% at p99 for the stage; a user's "Map of the Problematique"
preset (sequencer + a FIR amp profile from a Kemper + gate) 63.5% p99 from flash and 62.9% from the SD card, 0 blocks over budget;
sequencer + FIR crunch + a convolution cab 73.5%; sequencer + NAM Lite + cab 133% (does not fit). Not measured on a real guitar
signal (pick attacks make the shifter jump, which costs more) nor over a whole pattern.

Fuzz Maker: 95 to 114% of a core on the P4 (emulator figures of the fuzz-maker project); preparing it puts about 20 KB on the
stack in `CircuitT::dc_point()` (`Static` 2.9 KB, a `LinT<double>` 8.8 KB, the matrices of `build_base`), which overflowed the
control task.

### Emulator and board

2026-12-22, one board (rev v3.2, ESP-IDF 6.1, 400 MHz, 256 KiB of L2 in lines of 128 bytes, code from PSRAM), the same two programs on it and in the
emulator (0.51 and 1.6.0 agree). `probes/core`, cycles, where the emulator says 1 per instruction:

- Results: fadd, fmul, fcvt, fmv and comparisons can be used after 3, fmadd after 4, loads and mul after 2. Without a wait each takes 1. Two
  results in a row into the same float register: one more. A float to store is not waited for.
- fdiv and fsqrt: 17, one at a time (4 to 6 for 1 / 1, which misled a first test); integer instructions go on meanwhile.
- A branch taken or a jump: 2 more, less in some loops.
- Reads 128 bytes apart, each waiting for the one before (5 instructions a turn): 5.0 in the first cache, 14.0 from L2, 166 from PSRAM. Writing PSRAM in order: 11.5
  a word against 4.0 in internal RAM.

`probes/stages`, % of a 64-frame block, each effect alone at its default settings; "predicted" is `tools/p4_cost.py`, at rest. One value of it was
chosen on these effects (1 cycle for a jump), the others are the figures above. Error 4.5% rms and 8.2% at worst; one factor for every
effect would give 13% and 38%, so the gap is mostly the waits for float results and divisions, not the PSRAM: effects without
any PSRAM have it too. The lines read from PSRAM matter for the delays (up to 0.8% of a block). Alone, an effect finds its data in the
caches: in the firmware, with a model and the screen drawing, it pays more misses, and that is not in the prediction.

| Effect | Board, rest | Board, notes | Worst block, notes | Emulator, rest | Predicted, rest |
|---|---|---|---|---|---|
| pitch | 5.94 | 10.25 | 17.50 | 5.15 | 6.1 |
| delay_single | 5.97 | 6.12 | 6.56 | 4.04 | 6.1 |
| delay_dual | 8.28 | 8.40 | 8.89 | 5.09 | 8.5 |
| delay_twotap | 6.56 | 6.68 | 7.08 | 4.41 | 6.6 |
| delay_serial | 8.28 | 8.41 | 9.01 | 5.30 | 8.6 |
| delay_rhythm | 7.83 | 7.97 | 8.38 | 5.19 | 8.1 |
| pitch_sequencer | 5.54 | 9.89 | 18.23 | 4.64 | 5.3 |
| reverb | 9.92 | 9.92 | 10.39 | 6.82 | 10.0 |
| ambience | 17.12 | 17.12 | 17.60 | 11.52 | 17.5 |
| spring | 17.19 | 17.18 | 17.64 | 11.49 | 16.1 |
| compressor | 1.93 | 1.90 | 2.33 | 1.26 | 1.9 |
| treble_booster | 3.80 | 3.80 | 4.19 | 2.54 | 3.5 |
| phaser_90 | 8.98 | 8.98 | 9.34 | 3.70 | 8.6 |
| chorus | 2.70 | 2.70 | 3.10 | 1.92 | 2.7 |
| tremolo | 0.53 | 0.53 | 0.96 | 0.38 | 0.5 |
| centaur | 7.24 | 7.24 | 7.63 | 5.24 | 6.6 |
| equalizer | 0.92 | 0.92 | 1.32 | 0.65 | 0.9 |
| screamer | 6.86 | 6.86 | 7.23 | 3.94 | 6.3 |
| super_drive | 6.86 | 6.85 | 7.23 | 3.94 | 6.3 |
| big_fuzz | 16.89 | 16.89 | 17.22 | 11.26 | 15.7 |
| round_fuzz | 11.54 | 13.20 | 16.98 | 7.64 | 11.5 |
| delay_crystal | 11.77 | 11.97 | 12.84 | 7.29 | 12.2 |
| remy_drive | 8.01 | 7.95 | 8.40 | 4.79 | 7.6 |
| synth_sequencer | 13.57 | 17.60 | 25.20 | 10.58 | 12.9 |

The vector instructions of the NAM kernels (`probes/core`): one cycle each like in the emulator, but 2 for srcmb; a result can be used after 3 for vmul, 2 for a load
and srcmb, 1 for the others.

An area of PSRAM read once per block, one read every 64 bytes, cycles per read, while the other core does nothing, reads 1 MB of PSRAM over and over, or fills it:

| Area | Idle | Reading | Writing |
|---|---|---|---|
| 32 KiB | 4.8 | 153 | 110 |
| 96 KiB | 12.5 | 162 | 125 |
| 160 KiB | 12.5 | 162 | 109 |

So whatever a block reads from PSRAM is lost between two blocks once the other core works through the PSRAM.

Whole presets, `tools/p4_preset.py` against Board B (live firmware, screen, card, alone in its room, no guitar played), mean % of a block. "Drawing" on the board is the mean
of the blocks during which the screen draws, computed from the means at rest and with the volume changed 10 times a second (the screen then draws 11 to 12% of the time):

| Preset | Emulator | Predicted, rest | Board, rest | Predicted, drawing | Board, drawing | Board, worst block | Late per 5 s |
|---|---|---|---|---|---|---|---|
| AC30 Top Boost (NAM, IR) | 43.2 | 52.6 | 58.7 (up to 62.4 after other starts) | 72.3 | 89 | 142 | 97, all while it draws |
| Mars 59 Drive (FIR) | 19.4 | 25.2 | 30.4 | 41.5 | 48 | 71 | 0 |
| Amp V4 Fuzz (FIR) | 19.9 | 25.9 | 30.8 | 42.4 | 49 | 79 | 0 |

The prediction is about 5 points low on all three at rest, most of it the room, which the emulator does not have. Same board, same start, in its room (alone)
then out of it: AC30 58.4 and 54.6-54.8%, Mars 59 Drive 29.2 and 26.4%, the network task 10.3 and 1.4% of core 0. So being in a room costs the audio core 3 to 4 points
before anyone joins, and without it the prediction is 4 to 5% low (52.6 for 54.7, 25.2 for 26.4).
The two values of the screen's model were
chosen on these presets. While it draws, about 430 lines a block come from PSRAM with the AC30, 144 of them the spectra of the cabinet
(`multiplyAccumulateRing`), and 400 with the FIR amps, 80 of them their filters.

Internal RAM while a node is rebuilt (Board B, screen and card; about 13 KB free in a room before the change). In the emulator with the AC30 the chain takes 16 to 28 KB
and the node of a room 25 KB. Before: leaving the room reset the board every time (3 of 3), a FreeRTOS mutex that could not be made. With the chain kept and the node in PSRAM:
leaving works (0.05 s), but one reset in 53 mode, room and preset changes in a row, with pauses of 0 to 2 s. With the small FreeRTOS objects in PSRAM too: none in
250. The AC30 costs the same (58.4% in a room). The lowest free internal RAM is still 0 to 1 KB for a moment.

### Stage guard

Checked on the board: Marshall + Reverb + TwoTap at 68.8%, an Ambience refused, a single delay accepted (74.3% expected, 74.4%
measured). Not guarded: a preset whose stages do not fit (selected as saved), a model or cab change (`SetModel`, `SetCabinet`).

## Audio files

### Track player on the emulator

ESP32-P4 emulator (`run_emu.sh`, "Track player" phase), 400 MHz as modelled: decode about 2.7-3.3% of one core (scalar minimp3, no
SIMD), 44.1 -> 48 kHz resampling 1.3% with the PIE kernel (`platforms/esp32p4/main/resample_pie.cpp`, 6.2% portable) and about 0%
at 48 kHz (bypass). The kernel must stay bit-exact: `platforms/esp32p4/probes/resample_pie/run.sh` must print 0 samples differ.
Emulator numbers, not silicon timing.

## Tuner

### Cost

Cost: about 37 us per analysis on the host (Apple silicon, vectorized; 0.09% of one core at 23 analyses/s); silence skips the
search. Not measured on the ESP32-P4: about 330k multiply-adds per analysis, ASSUMED 2-3 cycles each when scalar, so 5-6% of one
400 MHz core. On the P4 live mode starts the service task (`playerTaskMain`: `NodeController::service()`, core 0, priority 8, 5
ms), which runs the analysis; not measured there yet.

## Control protocol

### On the board

Measured on the board (Jam, Marshall 1959 FIR profile, no Ethernet): the window shows the board's state and health; a full state
is 5.6 KB; audio 47.8% mean, 49.3% worst, 0 blocks over budget while connected. Commands run on the control task (see P4 threads).
Live mode starts the audio before the network, which comes up in a task of its own (`net-up`, core 0, priority 3): measured on the
board without a cable, the sound and the status lines start 3 s after reset (the network search used to hold them for 60 s). The
serial thread writes each JSON line in one `uart_write_bytes` call (the driver holds the UART for the whole line), so a log line
of another task cannot cut a long reply (a 15 KB `describe` takes 0.16 s at 921600 baud). Not measured: TCP on the board, the cost
of a notification burst on the audio, the stack high water of the two control threads.

## Desktop

### Callback timing

Measured on macOS with BlackHole (virtual, so timing says nothing about hardware): 64-frame buffers, callback mean 13-23 us, worst
43-64 us. The latency printed at startup is computed from buffer sizes (ASSUMED).

### Rate adapter

Measured on the host for 44.1/48/88.2/96/176.4/192 kHz in every direction: tone SNR 79-94 dB, flat within 0.03 dB up to 18 kHz,
images and aliases above the lower Nyquist under -60 dB, about 0.5 ms per direction (0.25 ms between the high rates), 0.03-0.13%
of one Apple-silicon core per direction. The adapter adds a 4-frame FIFO (rounding of the two converters); `jamzero` prints the
computed round trip (1.19 ms at 44.1 kHz). Measured on the MacBook Pro speakers (44.1 kHz): 0 frames starved, callback mean 18-26
us.

### Audio library

MacBook Pro, macOS, 48 kHz, December 2026. Round trip of clicks through BlackHole (a virtual device: it compares the software, it says
nothing about a converter), the same in every run:

| Buffer | miniaudio 0.11.26 | RtAudio 6.0.1, one stream | Two streams and `DriftRing` |
| --- | --- | --- | --- |
| 64 frames | 384 frames, 8.0 ms | 192 frames, 4.0 ms | 307 frames, 6.4 ms |
| 128 frames | 640 frames, 13.3 ms | 384 frames, 8.0 ms | 563 frames, 11.7 ms |

Two devices (a sine read from BlackHole, a silent output on the speakers, 64 frames): no break in 5 minutes with either library alone, nor
in 30 s with the ring, the input at 48 or 44.1 kHz. These two clocks are close: the drift itself is covered by `test_drift_ring` only
(simulated, up to 300 ppm).

Windows (WASAPI shared, one computer, by ear): sound broken up all the time with the first ring, whose reserve was one callback on each
side. Simulated packets of 128 to 1056 frames cut into callbacks of 64 (`test_drift_ring`, host): 1,800 to 17,000 gaps in 40 s with that ring,
none with the one that follows the packets, for a reserve of about 20 ms with 10 ms packets. Not measured: that ring on Windows.

A room between a Windows computer (0.3.1) and a board, same network: broken sound on the computer, by ear; the board lost no packet but its
jitter buffer swung between 0.2 and about 9 ms around 4.6 ms, and its underruns went from 3 to 7 in a few minutes. Reproduced on the
Mac with two nodes over loopback, one asked for its blocks in packets of 10 ms: 6,287 of 7,500 received blocks not ready in 10 s; 0 in 30 s once the
receive queue follows the packets (`AooSessionConfig::devicePackets`). Virtual clock (`test_aoo_session`, 7 s): 4,543 blocks missed, then 0.
Not measured: the correction on Windows.

Komplete Audio 6 (44.1 kHz, one stream, 64 and 128 frames, a guitar, 8 to 22 s per run): no late block, no gap. macOS's Voice Isolation
microphone mode, kept per app, takes a guitar for noise: the same app received -18 dBFS down to digital silence with it, -3 to -14 dBFS
started from a terminal (which has its own mode). Standard mode brings the guitar back.

## Web

### WebAssembly cost

Measured 2026-12-15 in Node.js 26 (V8, the engine of Chrome) on an Apple-silicon MacBook, `jamzero.wasm` built with `-O3
-msimd128`: 20 s of a 110 Hz tone rendered offline (`createOfflineEngine`), time over audio time. Deez D4 Lead (FIR amp):
1.25%; with a Screamer before the amp, a single delay and a reverb after it: 2.08%; with a Pitch and a Big Fuzz too: 3.26%;
with the Fuzz Maker too: 7.83%. Not measured in a browser's AudioWorklet, nor on a phone.

### Checks in browsers

Headless Chrome 159 and Firefox 159 on macOS (`test/browser` of the package): sound out of the AudioWorklet (RMS 0.22 of a
0.2 tone through Mars 59 Crunch), a preset chosen and a stage added by the client, the export; the pedal's screens drawn in
a canvas, a preset chosen by taps and the amp's gain moved from 4.6 to 8.9 by a tap, both followed by the node that plays.

`PresetPlayer` (`test/browser/player.html`, 2026-12-23, same browsers, files on localhost): 100 ms (Chrome) and 248 ms (Firefox) from the
first `play()` to the sound, wasm, preset, amp profile and recording included; Mars 59 Crunch, then Deez D4 Lead at gain 8: RMS 0.23 and
0.16, silence once paused. Built with Vite 7 from the npm archive: the page's files are 0.59 MB of `jamzero.wasm` (gzip) and 8 KB of
JavaScript; the screens' module (0.94 MB) is only downloaded when they are used. The website's preset page (Nuxt development server, Chrome 159, macOS): the pedal opened, a gain moved by touch
while it plays, a fake audio interface; `outputLatency` said 35 ms. Not heard, not tried with a real interface, in Safari nor on a phone.

## UI

### Screen held by the card's folders

Board 1 (rev v3.2), live firmware, in an encrypted room of two, a FIR preset, 2026-12-20. A temporary build touched the tabs and the page
buttons of the presets every 2 s. The Presets, Library and Player screens asked for the file lists every 2 s, as on a computer; the
command reads every folder of the microSD card and the UI task waits for it.

| | List read every 2 s | Never on the pedal |
|---|---|---|
| Wait for that command | 680-774 ms | none sent |
| Worst redraw on Presets (the wait included) | 819 ms | 108 ms |
| Core 0, control task, on Presets | 16-18% | 0.9% |

What is left is the drawing: a new screen or page takes about 75 to 110 ms in a room.

### Drawing a computer's window

Host (MacBook, Apple M3 Max, Release), 2026-12-20, a throw-away program on `UiView` with the test device, Effects screen, drawing only (no
OpenGL, no texture upload), means of 50 to 1000 runs. 1200 x 700 points at density 2 (2400 x 1400 pixels):

| | Mean |
|---|---|
| Window resized: new widgets and the whole screen drawn | 9.7 ms |
| Whole screen drawn again | 0.46 ms |
| Page of another block opened | 0.87 ms |
| Update with nothing to draw | 0.0006 ms |
| Whole screen at 5120 x 2880 | 0.99 ms |

Not measured: Windows, a slower computer.

### Late-block indicator and redraws

it used to follow the live total, so an overloaded node (NAM Lite + cab, every block late) changed the text at every frame and the
P4 redrew 35-45 times per second, which through the shared L2 cache doubled the audio core's costs (NAM 74 -> 113%, cab 14 -> 27%
of a block; whole block about 101% without the UI task, 159% with it). Now 2-4 redraws per second there and 109%. The panel's own
refresh costs nothing measurable.
