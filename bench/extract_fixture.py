#!/usr/bin/env python3
"""Cut a one-symbol excerpt out of a live capture (see include/market/DepthCapture.h).

Keeps every line of SYMBOL (frames and REST snapshots) from the start of the capture until N_CHECKPOINTS
checkpoint snapshots of that symbol have been seen, plus the frames needed to line the last one up
(20 more frames). Lines are kept verbatim and in order, so a replay processes exactly what the live
handler processed.

Usage: python3 -I bench/extract_fixture.py CAPTURE SYMBOL N_CHECKPOINTS > fixture.jsonl
"""
import sys


def main(path, symbol, n_checkpoints):
    snapshot_prefix = '{"snapshot":"%s"' % symbol
    frame_marker = '"s":"%s"' % symbol
    checkpoints = 0
    frames_after_last = None
    with open(path) as f:
        for line in f:
            is_snapshot = line.startswith(snapshot_prefix)
            if not is_snapshot and frame_marker not in line:
                continue
            sys.stdout.write(line)
            if is_snapshot and '"purpose":"checkpoint"' in line:
                checkpoints += 1
                if checkpoints == n_checkpoints:
                    frames_after_last = 0
            elif frames_after_last is not None:
                frames_after_last += 1
                if frames_after_last >= 20:
                    return


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]))
