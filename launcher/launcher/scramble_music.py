# Makes assets/vimp_music.bin, VI-MP's menu music as built into VI-MP.exe (RCDATA 22): the MP3
# scrambled with the byte stream vimp_client.inc's MenuMusicApply undoes, so the exe holds no
# readable music file. Usage: python scramble_music.py <in.mp3> <out.bin>
import sys

def scramble(data: bytes) -> bytes:
    out = bytearray(len(data))
    key = 0x9E3779B9
    for i, b in enumerate(data):
        key = (key * 1664525 + 1013904223) & 0xFFFFFFFF
        out[i] = b ^ (key >> 24)
    return bytes(out)

if __name__ == "__main__":
    with open(sys.argv[1], "rb") as f:
        data = f.read()
    with open(sys.argv[2], "wb") as f:
        f.write(scramble(data))
