#!/usr/bin/env python3
"""Builds the SNES's sound memory image from a pack: the sound program (src/hal/snes/
sound_spc.s, assembled with snes-dk's tools/spcasm.py) and after it every song of the pack in
the program's form, samples as BRR; and the assembly that puts the image into the ROM.

usage: snes_sound.py SPCASM PROGRAM.s PACK OUT.s [IMAGE.bin]

Songs are numbered by the order of their SONG chunks in the pack (as bmSoundSongChunk counts
them); sound_snes.c finds a song's number by its name the same way. The image is loaded from
$0400 (the program's .org); the echo buffer lies at the top of sound memory.

The program's song header (all little endian):
   0 flags (1: effect)        1 intensity (the song's start mode)
   2 ticks per frame, 16.16 (4 bytes)
   6 length in ticks          8 loop tick (0xFFFF: plays once)
  10 the event to loop to     12 the first event      14 the events' end
  16 the instruments          18 echo delay (EDL, 16 ms units)    19 echo feedback (0-127)
  20 the layers' fade step (0-4096 a frame)          22 the layers' ranges (16 bytes)
an instrument (16 bytes): 0 sample number, 1 volume, 2 pan, 3 sustain, 4 attack, 6 decay,
  8 release (words), 10 layer, 12 the DSP's pitch at key 60 (word)
an event (8 bytes): 0 tick (word), 2 length in frames (word), 4 instrument, 5 key, 6 velocity
"""
import struct
import subprocess
import sys
import tempfile

RATE = 18157
DSP_RATE = 32000
LAYER_FULL = 4096
LAYER_STEP = 96
SONG_HEADER = 40
DIR_ENTRIES_MAX = 128


def read_pack(path):
    data = open(path, "rb").read()
    if data[:4] != b"BMPK":
        sys.exit("snes_sound: %s is no pack" % path)
    count, toc = struct.unpack_from("<II", data, 20)   # (after magic, versions, profile, size)
    songs = []
    for i in range(count):
        cid, off, size, unpacked, comp = struct.unpack_from("<4sIIIB", data, toc + i * 24)
        if cid == b"SONG":
            absent = comp & 0x40
            songs.append(None if absent or size == 0 else data[off:off + size])
    return songs


# --- BRR ----------------------------------------------------------------------------------------

def clamp16(v):
    return -32768 if v < -32768 else 32767 if v > 32767 else v


def decode_one(nib, shift, filt, p1, p2):
    """One sample as the DSP makes it (blargg's snes_spc): p1, p2 the last two outputs."""
    s = (nib << shift) >> 1
    if shift >= 13:
        s = -2048 if nib < 0 else 0
    q2 = p2 >> 1
    if filt == 2:
        s += p1 - q2 + (q2 >> 4) + ((p1 * -3) >> 6)
    elif filt == 3:
        s += p1 - q2 + ((p1 * -13) >> 7) + ((q2 * 3) >> 4)
    elif filt == 1:
        s += (p1 >> 1) + ((-p1) >> 5)
    s = clamp16(s)
    s = ((s * 2) + 0x8000 & 0xFFFF) - 0x8000
    return s


def encode_block(target, p1, p2, filters):
    """The best 16 samples of `target` (16-bit): (error, header shift/filter, nibbles, p1, p2)."""
    best = None
    for filt in filters:
        for shift in range(13):
            err = 0
            a, b = p1, p2
            nibs = []
            for t in target:
                # the nibble that comes nearest: try the rounded guess and its neighbours
                base = decode_one(0, shift, filt, a, b)
                step = (1 << shift)
                guess = int(round((t - base) / step)) if step else 0
                cand = None
                for n in (guess - 1, guess, guess + 1):
                    n = -8 if n < -8 else 7 if n > 7 else n
                    out = decode_one(n, shift, filt, a, b)
                    e = (out - t) ** 2
                    if cand is None or e < cand[0]:
                        cand = (e, n, out)
                err += cand[0]
                nibs.append(cand[1])
                a, b = cand[2], a
                if best is not None and err >= best[0]:
                    break
            else:
                if best is None or err < best[0]:
                    best = (err, shift, filt, nibs, a, b)
    return best


def brr(samples, loop_start=None):
    """16-bit samples (a multiple of 16 long) as BRR; loop_start: a sample index (a multiple of
    16) the sound repeats from, or None."""
    out = bytearray()
    p1 = p2 = 0
    blocks = len(samples) // 16
    for k in range(blocks):
        part = samples[k * 16:(k + 1) * 16]
        # The first block and the one looped to start without prediction (their predecessors
        # differ between the first time and the loop).
        plain = k == 0 or (loop_start is not None and k * 16 == loop_start)
        _, shift, filt, nibs, p1, p2 = encode_block(part, p1, p2, (0,) if plain else (0, 1, 2, 3))
        head = shift << 4 | filt << 2
        if k == blocks - 1:
            head |= 1 | (2 if loop_start is not None else 0)
        out.append(head)
        for i in range(0, 16, 2):
            out.append((nibs[i] & 15) << 4 | (nibs[i + 1] & 15))
    return bytes(out)


def waves():
    """The engine's built-in waves (sound-format.md) as 16-bit samples."""
    q = [0, 12, 25, 37, 49, 60, 71, 81, 90, 98, 106, 112, 117, 122, 125, 126, 127]
    w = [[], [], [], [], [], []]
    for i in range(64):
        w[0].append(100 if i < 8 else -100)
        w[1].append(100 if i < 16 else -100)
        w[2].append(100 if i < 32 else -100)
        w[3].append(-124 + 4 * i)
        w[4].append(-124 + 8 * i if i < 32 else 124 - 8 * (i - 32))
        quad, qq = i >> 4, i & 15
        v = q[qq] if quad in (0, 2) else q[16 - qq]
        w[5].append(-v if quad >= 2 else v)
    noise = []
    lfsr = 0x1ACE5
    for _ in range(2048):
        lfsr = (lfsr >> 1) ^ (0xB400 if lfsr & 1 else 0)
        noise.append((lfsr & 0xFF) - 128)
    w.append(noise)
    return [[s * 256 for s in x] for x in w]


def sample_brr(data, loop):
    """A song's 8-bit sample (loop: its loop start or None) as BRR, padded and unrolled so that
    the loop starts and ends on 16-sample blocks."""
    s = [b - 256 if b > 127 else b for b in data]
    s = [x * 256 for x in s]
    if loop is None:
        s += [0] * (-len(s) % 16)
        if not s:
            s = [0] * 16
        return brr(s, None)
    head = (-loop) % 16                       # silence before: the loop starts on a block
    s = [0] * head + s
    loop += head
    body = s[loop:]
    reps = 1
    while (len(body) * reps) % 16:
        reps += 1
    s = s[:loop] + body * reps
    return brr(s, loop)


# --- Songs --------------------------------------------------------------------------------------

def parse_song(c):
    (name, flags, ninst, ntracks, nev, length, loop, tpf, delay, fb, fade,
     off_inst, off_ev, off_smp) = struct.unpack_from("<HHHHIIIIHBBIII", c, 0)
    insts = []
    for i in range(ninst):
        (wave, vol, pan, sus, att, dec, rel, layer, soff, slen, sloop, step) = struct.unpack_from(
            "<BBbBHHHHIIII", c, off_inst + i * 28)
        insts.append(dict(wave=wave, vol=vol, pan=pan, sus=sus, att=att, dec=dec, rel=rel, layer=layer,
                          soff=soff, slen=slen, sloop=None if sloop == 0xFFFFFFFF else sloop, step=step))
    events = []
    for i in range(nev):
        tick, ln, inst, key, vel = struct.unpack_from("<IHBBB", c, off_ev + i * 12)
        events.append((tick, ln, inst, key, vel))
    if flags & 2:
        ranges = list(c[SONG_HEADER:SONG_HEADER + 16])
    else:
        ranges = [l | 0xF0 for l in range(16)]
    return dict(flags=flags, length=length, loop=None if loop == 0xFFFFFFFF else loop, tpf=tpf, delay=delay,
                fb=fb, fade=fade, insts=insts, events=events, ranges=ranges, data=c, off_smp=off_smp)


def main():
    if len(sys.argv) not in (5, 6):
        sys.exit(__doc__)
    spcasm, program, pack, out = sys.argv[1:5]
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run([sys.executable, spcasm, program, tmp + "/p.bin", "--symbols", tmp + "/p.sym"],
                       check=True, stdout=subprocess.DEVNULL)
        code = bytearray(open(tmp + "/p.bin", "rb").read())
        sym = {}
        for line in open(tmp + "/p.sym"):
            n, v = line.split()
            sym[n] = int(v, 16)
    base = 0x0400
    songs = [parse_song(c) if c is not None else None for c in read_pack(pack)]

    # Samples: the 7 waves, then each song's sampled instruments.
    srcs = []
    for w in waves():
        srcs.append(brr(w, 0))
    inst_src = []
    for song in songs:
        m = []
        if song is not None:
            for ins in song["insts"]:
                if ins["wave"] == 255:
                    raw = song["data"][ins["soff"]:ins["soff"] + ins["slen"]]   # (from the chunk's start)
                    srcs.append(sample_brr(raw, ins["sloop"]))
                    m.append(len(srcs) - 1)
                else:
                    m.append(min(ins["wave"], 6))
        inst_src.append(m)
    if len(srcs) > DIR_ENTRIES_MAX:
        sys.exit("snes_sound: too many samples (%d)" % len(srcs))

    # Layout: the program, the sample directory (on a page), the samples, the songs.
    image = bytearray(code)
    at = base + len(image)
    dir_at = (at + 255) & ~255
    image += bytes(dir_at - at)
    image += bytes(4 * len(srcs))
    src_at = []
    for b in srcs:
        src_at.append(base + len(image))
        image += b
    for i, a in enumerate(src_at):
        loop = a   # (a wave loops to its start; a sample's loop block is found below)
        struct.pack_into("<HH", image, dir_at - base + 4 * i, a, loop)
    # A sample's loop address: the block where its loop starts (recomputed from the sample).
    k = 7
    for song in songs:
        if song is None:
            continue
        for ins in song["insts"]:
            if ins["wave"] != 255:
                continue
            if ins["sloop"] is not None:
                head = (-ins["sloop"]) % 16
                loop_block = (ins["sloop"] + head) // 16
                struct.pack_into("<H", image, dir_at - base + 4 * k + 2, src_at[k] + loop_block * 9)
            k += 1

    def echo_units(delay_samples):
        if delay_samples == 0:
            return 0
        ms = delay_samples * 1000.0 / RATE
        return max(1, min(15, int(round(ms / 16.0))))

    max_edl = max([echo_units(s["delay"]) for s in songs if s is not None] + [0])
    headers = []
    for n, song in enumerate(songs):
        if song is None:
            headers.append(0)
            continue
        insts_at = base + len(image)
        for i, ins in enumerate(song["insts"]):
            if ins["wave"] == 255:
                step = ins["step"]
            elif ins["wave"] == 6:
                step = 4096
            else:
                step = 3777
            p60 = max(1, min(0x3FFF, int(round(step * RATE / DSP_RATE))))
            image += struct.pack("<BBbBHHHBBHH", inst_src[n][i], ins["vol"], ins["pan"], ins["sus"],
                                 ins["att"], ins["dec"], ins["rel"], ins["layer"] & 15, 0, p60, 0)
        ev_at = base + len(image)
        loop_ev = None
        length = song["length"]
        tpf = song["tpf"] or 1
        kept = [e for e in song["events"] if e[0] < length]
        for i, (tick, ln, inst, key, vel) in enumerate(kept):
            frames = max(1, min(65535, (ln << 16) // tpf))
            image += struct.pack("<HHBBBB", min(tick, 0xFFFF), frames, inst, key, vel, 0)
            if song["loop"] is not None and loop_ev is None and tick >= song["loop"]:
                loop_ev = ev_at + 8 * i
        ev_end = base + len(image)
        if loop_ev is None:
            loop_ev = ev_end
        fade = song["fade"] * 4
        step = LAYER_STEP if fade == 0 else (LAYER_FULL + fade - 1) // fade
        intensity = 15 - ((song["flags"] >> 8) & 15)
        headers.append(base + len(image))
        image += struct.pack("<BBIHHHHHHBBH", song["flags"] & 1, intensity, tpf, min(length, 0xFFFF),
                             0xFFFF if song["loop"] is None else min(song["loop"], 0xFFFE), loop_ev, ev_at, ev_end,
                             insts_at, echo_units(song["delay"]), min(127, song["fb"] // 2), step)
        image += bytes(song["ranges"])
    table_at = base + len(image)
    for h in headers:
        image += struct.pack("<H", h)

    # The echo buffer at the top; what is left must hold everything.
    esa_page = (0x10000 - max_edl * 2048) >> 8 if max_edl else 0xFF
    while base + len(image) > esa_page * 256 and max_edl > 0:
        max_edl -= 1
        esa_page = (0x10000 - max_edl * 2048) >> 8 if max_edl else 0xFF
    if base + len(image) > esa_page * 256:
        sys.exit("snes_sound: the songs do not fit (%d bytes)" % (base + len(image)))
    # Songs with more echo than there is room for get what there is.
    for h in headers:
        if h:
            o = h - base + 18
            image[o] = min(image[o], max_edl)
    hd = sym["header"] - base
    image[hd:hd + 6] = struct.pack("<BBBBH", dir_at >> 8, esa_page, max_edl, len(songs), table_at)
    if len(sys.argv) == 6:
        open(sys.argv[5], "wb").write(image)

    # The ROM: pieces of 2046 bytes (a multiple of the loader's 3: sound_snes.c) in read-only
    # data, the last padded to a multiple of 3, and a table of them.
    lines = ["; Made by tools/snes_sound.py: the sound memory image (%d bytes from $%04x, %d songs," % (len(image), base, len(songs)),
             "; %d samples, echo %d ms at the top)." % (len(srcs), max_edl * 16), ""]
    piece = 2046
    count = (len(image) + piece - 1) // piece
    for i in range(count):
        part = image[i * piece:(i + 1) * piece]
        part += bytes(-len(part) % 3)
        lines.append("\t.section .rodata.bm_snes_sound_%d,\"a\",@progbits" % i)
        lines.append("bm_snes_sound_%d:" % i)
        for j in range(0, len(part), 32):
            lines.append("\t.byte\t" + ", ".join(str(b) for b in part[j:j + 32]))
    lines += ["", "\t.section .rodata.bm_snes_sound,\"a\",@progbits", "\t.globl\tbm_snes_sound_pieces",
              "bm_snes_sound_pieces:"]
    for i in range(count):
        lines.append("\t.long\tbm_snes_sound_%d" % i)
    lines += ["\t.globl\tbm_snes_sound_size", "bm_snes_sound_size:",
              "\t.short\t%d" % len(image), "\t.globl\tbm_snes_sound_start", "bm_snes_sound_start:",
              "\t.short\t%d, %d" % (base, sym["start"]), ""]
    open(out, "w").write("\n".join(lines))
    print("snes_sound: %d bytes, %d songs, %d samples, echo %d ms" % (len(image), len(songs), len(srcs), max_edl * 16))


if __name__ == "__main__":
    main()
