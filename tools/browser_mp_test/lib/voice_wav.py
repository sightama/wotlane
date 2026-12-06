# ABOUTME: Writes a speech-like test signal for a fake microphone (Chromium --use-file-for-fake-audio-capture): noise shaped by a
# ABOUTME: syllable-rate envelope, never silent for long, so a voice check measures a talking stream. Usage: python3 voice_wav.py <out.wav> [seconds]
import math
import random
import struct
import sys
import wave

RATE = 48000


def main():
    if len(sys.argv) < 2:
        print('usage: python3 voice_wav.py <out.wav> [seconds]')
        sys.exit(2)
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0
    rng = random.Random(7)   # the same file every time
    frames = bytearray()
    lp = 0.0
    for i in range(int(RATE * seconds)):
        t = i / RATE
        envelope = 0.35 + 0.3 * (1 + math.sin(2 * math.pi * 4.0 * t)) / 2   # about four syllables a second
        lp += 0.25 * (rng.uniform(-1, 1) - lp)                               # noise with less top end, nearer a voice
        tone = 0.3 * math.sin(2 * math.pi * 180 * t)                         # a voiced fundamental
        v = max(-1.0, min(1.0, envelope * (0.7 * lp + tone)))
        frames += struct.pack('<h', int(v * 30000))
    with wave.open(sys.argv[1], 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(bytes(frames))


if __name__ == '__main__':
    main()
