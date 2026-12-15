#!/usr/bin/env python3
"""Запуск xv6 в QEMU и сбор адресов от `aslrprobe N`.

Использование:
    collect.py <каталог xv6> <N> <выходной csv> [команды до замера, ...]
Пример:
    collect.py ../.. 256 data/random.csv "aslrctl 1"
Выходной CSV: code,data,end,local,brk,heap,reloc
"""
import csv, os, re, signal, subprocess, sys, threading, time

LINE = re.compile(r"SAMPLE code=0x([0-9A-Fa-f]+) data=0x([0-9A-Fa-f]+) "
                  r"end=0x([0-9A-Fa-f]+) local=0x([0-9A-Fa-f]+) "
                  r"brk=0x([0-9A-Fa-f]+) heap=0x([0-9A-Fa-f]+) reloc=(\d)")


def collect(xv6, n, pre, timeout=600):
    p = subprocess.Popen(
        ["qemu-system-riscv64", "-machine", "virt", "-bios", "none",
         "-kernel", "kernel/kernel", "-m", "128M", "-smp", "3", "-nographic",
         "-global", "virtio-mmio.force-legacy=false",
         "-drive", "file=fs.img,if=none,format=raw,id=x0",
         "-device", "virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0"],
        cwd=xv6, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, start_new_session=True)
    buf = bytearray()

    def reader():
        while True:
            b = p.stdout.read(1)
            if not b:
                break
            buf.extend(b)
    threading.Thread(target=reader, daemon=True).start()

    def wait(pred, t):
        end = time.time() + t
        while time.time() < end:
            if pred(bytes(buf).decode(errors="replace")):
                return True
            time.sleep(0.1)
        return False
    try:
        if not wait(lambda s: "init: starting sh" in s, 60):
            raise RuntimeError("xv6 не загрузился")
        time.sleep(1)
        for c in pre:
            mark = len(buf)
            p.stdin.write((c + "\n").encode()); p.stdin.flush()
            wait(lambda s: len(buf) > mark + len(c) + 2, 10)
            time.sleep(0.5)
        mark = len(buf)
        p.stdin.write(f"aslrprobe {n}\n".encode()); p.stdin.flush()
        wait(lambda s: len(LINE.findall(
            bytes(buf[mark:]).decode(errors="replace"))) >= n, timeout)
        text = bytes(buf[mark:]).decode(errors="replace")
    finally:
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except Exception:
            pass
    return [tuple(int(x, 16) for x in m[:6]) + (int(m[6]),)
            for m in LINE.findall(text)]


if __name__ == "__main__":
    xv6, n, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    rows = collect(xv6, n, sys.argv[4:])
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["code", "data", "end", "local", "brk", "heap", "reloc"])
        w.writerows(rows)
    print(f"{out}: {len(rows)} строк")
    if len(rows) != n:
        sys.exit(1)
