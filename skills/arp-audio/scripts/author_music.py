"""Write a 48 kHz mono source with a two-note pickup and one looping bar."""
import argparse
import json
import math
from pathlib import Path
import struct
import wave


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--bar-only", action="store_true", help="Loop from the first sample without a pickup")
    mode.add_argument("--cue", action="store_true", help="Make a shorter one-shot confirmation cue")
    args = parser.parse_args()
    rate = 48000
    eighth = rate // 4  # 120 BPM
    intro = (55, 62)
    bar = (67, 71, 74, 69, 64, 67, 66, 62)
    if args.bar_only:
        intro = ()
    if args.cue:
        eighth //= 2
        intro, bar = (72, 79), ()
    amplitude = 4096 if args.cue else 8192
    try:
        with args.output.open("xb") as stream, wave.open(stream, "wb") as track:
            track.setparams((1, 2, rate, 0, "NONE", "not compressed"))
            for note in intro + bar:
                hz = 440 * 2 ** ((note - 69) / 12)
                pcm = bytearray()
                for i in range(eighth):
                    envelope = math.sin(math.pi * i / (eighth - 1)) ** 2
                    sample = math.sin(math.tau * i * hz / rate) * envelope
                    pcm.extend(struct.pack("<h", round(amplitude * sample)))
                track.writeframes(pcm)
    except FileExistsError:
        raise SystemExit("ARP-MUSIC-OUTPUT-EXISTS")
    frames = (len(intro) + len(bar)) * eighth
    if args.cue:
        print(json.dumps({"sampleRate": rate, "frames": frames, "loop": False}))
    else:
        print(json.dumps({"sampleRate": rate, "loopStart": len(intro) * eighth, "loopEnd": frames}))


if __name__ == "__main__":
    main()
