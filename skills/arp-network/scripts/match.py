"""Exercise actual host/client processes. Only stdin control and JSON observations live here."""
import argparse
import asyncio
import json
from pathlib import Path


def check(actual, expected):
    if actual != expected:
        raise RuntimeError(f"ARP-MATCH-MISMATCH: got {actual!r}, expected {expected!r}")


def snapshot(revision, online, sequence, x):
    return dict(revision=revision, online=online, sequence=sequence, x=x)


async def read(process, command=None):
    if command:
        process.stdin.write((command + "\n").encode("ascii"))
        await process.stdin.drain()
    line = await asyncio.wait_for(process.stdout.readline(), 10)
    if not line:
        raise RuntimeError(f"ARP-MATCH-EOF: {await process.stderr.read()!r}")
    return json.loads(line)


async def match(exe, trace=False):
    children = []
    timeline = []

    def observe(stage, actual, expected):
        check(actual, expected)
        if trace:
            timeline.append(dict(stage=stage, **actual))

    async def start(*args):
        pipe = asyncio.subprocess.PIPE
        process = await asyncio.create_subprocess_exec(
            str(exe), *map(str, args), stdin=pipe, stdout=pipe, stderr=pipe)
        children.append(process)
        return process

    async def reject(port, slot, diagnostic):
        denied = await start("--join", port, slot)
        out, err = await denied.communicate()
        check((denied.returncode, out, err.strip().decode()), (1, b"", diagnostic))

    try:
        host = await start("--host", 4)
        port = (await read(host))["port"]
        first = await start("--join", port, 1)
        check(await read(first), snapshot(1, 1, [0, 0], [25, 75]))
        second = await start("--join", port, 2)
        check(await read(second), snapshot(2, 3, [0, 0], [25, 75]))
        await reject(port, 1, "ARP-NET-OCCUPIED")
        moved = snapshot(3, 3, [1, 0], [26, 75])
        observe("move", await read(first, "right"), moved)
        observe("duplicate", await read(first, "repeat"), {"rejected": "ARP-NET-SEQUENCE"})
        observe("after-rejection", await read(second, "state"), moved)
        shared = snapshot(4, 3, [1, 1], [26, 74])
        check(await read(second, "left"), shared)
        observe("shared", await read(first, "state"), shared)

        # No leave message: the host must release ownership on real transport EOF.
        first.kill()
        await first.wait()
        while True:
            observed = await read(second, "state")
            if observed["online"] == 2:
                break
            check(observed, shared)
            await asyncio.sleep(.01)
        observe("disconnected", observed, snapshot(5, 2, [1, 1], [26, 74]))
        restored = await start("--join", port, 1)
        observe("rejoined", await read(restored), snapshot(6, 3, [1, 1], [26, 74]))
        observe("stale-after-rejoin", await read(restored, "repeat"), {"rejected": "ARP-NET-SEQUENCE"})
        observe("before-resume", await read(second, "state"), snapshot(6, 3, [1, 1], [26, 74]))
        synced = snapshot(7, 3, [2, 1], [27, 74])
        check(await read(restored, "right"), synced)
        observe("resumed", await read(second, "state"), synced)
        check(await read(restored, "leave"), snapshot(8, 2, [2, 1], [27, 74]))
        final = snapshot(9, 0, [2, 1], [27, 74])
        check(await read(second, "leave"), final)
        observe("closed", await read(host), final)
        for process in (restored, second, host):
            check(await process.wait(), 0)
            check((await process.stderr.read()).strip(),
                  b"ARP-NET-DISCONNECTED slot=1" if process is host else b"")
        await reject(port, 2, "ARP-NET-CONNECT")
        # The opposite failure direction: a joined client must not publish
        # another snapshot after losing the host.
        lost_host = await start("--host", 1)
        survivor = await start("--join", (await read(lost_host))["port"], 1)
        check(await read(survivor), snapshot(1, 1, [0, 0], [25, 75]))
        lost_host.kill()
        await lost_host.wait()
        out, err = await survivor.communicate(b"state\n")
        check((survivor.returncode, out), (1, b""))
        if err.strip() not in (b"ARP-NET-DISCONNECTED", b"ARP-NET-SEND"):
            raise RuntimeError(f"ARP-MATCH-HOST-LOSS: {err!r}")
        report = dict(final, reconnected=True, hostLoss=True, duplicate="ARP-NET-SEQUENCE", players=2)
        if trace:
            timeline.append(dict(stage="host-lost", diagnostic=err.strip().decode()))
            report["timeline"] = timeline
        return report
    finally:
        for process in children:
            if process.returncode is None:
                process.kill()
            await process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path(__file__).resolve().parents[1] / "tools/arp_room_sync.exe")
    parser.add_argument("--trace", action="store_true", help="Include observed snapshots and rejection diagnostics")
    args = parser.parse_args()
    print(json.dumps(asyncio.run(asyncio.wait_for(match(args.exe.resolve(), args.trace), 35))))
