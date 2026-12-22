#!/usr/bin/env python3
"""Optional stdlib-only benchmark runner for buffer-bridge.

Invokes the compiled buffer-bridge binary across a matrix of thread counts and
ring buffer capacities, parses the JSON exports, and emits a Markdown summary
table (and optional CSV output).
"""

from __future__ import annotations

import argparse
import csv
import json
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import List, Tuple


DEFAULT_THREADS: List[Tuple[int, int]] = [(1, 1), (2, 2), (4, 4), (8, 8)]
DEFAULT_CAPACITIES: List[int] = [4, 16, 64, 256]


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Benchmark matrix runner for buffer-bridge")
    parser.add_argument(
        "--binary",
        default="./bin/buffer-bridge",
        help="Path to the compiled buffer-bridge executable (default: ./bin/buffer-bridge)",
    )
    parser.add_argument(
        "--items",
        type=int,
        default=50000,
        help="Items per benchmark configuration (default: 50000)",
    )
    parser.add_argument(
        "--policy",
        choices=["block", "drop_oldest"],
        default="block",
        help="Backpressure policy to test (default: block)",
    )
    parser.add_argument(
        "--capacities",
        type=int,
        nargs="+",
        default=DEFAULT_CAPACITIES,
        help="Buffer capacities to sweep (default: 4 16 64 256)",
    )
    parser.add_argument(
        "--csv-out",
        default="",
        help="Optional path to save aggregated benchmark CSV",
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    binary = Path(args.binary)
    if not binary.is_file():
        print(f"Error: binary not found at {binary}. Run 'make build' first.", file=sys.stderr)
        return 1

    rows = []
    with tempfile.TemporaryDirectory() as tmpdir:
        for producers, consumers in DEFAULT_THREADS:
            for capacity in args.capacities:
                json_path = Path(tmpdir) / f"bench_{producers}x{consumers}_c{capacity}.json"
                cmd = [
                    str(binary),
                    "--producers", str(producers),
                    "--consumers", str(consumers),
                    "--capacity", str(capacity),
                    "--items", str(args.items),
                    "--policy", args.policy,
                    "--log-level", "quiet",
                    "--no-dashboard",
                    "--export-json", str(json_path),
                ]
                proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
                if proc.returncode != 0:
                    print(f"Run failed ({cmd}):\n{proc.stderr}", file=sys.stderr)
                    return proc.returncode

                data = json.loads(json_path.read_text(encoding="utf-8"))
                cfg = data["config"]
                met = data["metrics"]
                lat = met["latency_us"]
                rows.append({
                    "threads": f"{cfg['producers']}x{cfg['consumers']}",
                    "capacity": cfg["capacity"],
                    "policy": cfg["policy"],
                    "produced": met["produced"],
                    "consumed": met["consumed"],
                    "dropped": met["dropped"],
                    "throughput_ips": met["throughput_items_per_sec"],
                    "avg_us": lat["avg"],
                    "p95_us": lat["p95"],
                    "p99_us": lat["p99"],
                    "waits": met["wait_count"],
                })

    print("| Threads | Capacity | Policy | Produced | Consumed | Dropped | Throughput (items/s) | Avg (us) | P95 (us) | P99 (us) | Waits |")
    print("|--------:|---------:|:-------|---------:|---------:|--------:|---------------------:|---------:|---------:|---------:|------:|")
    for r in rows:
        print(
            f"| {r['threads']:>7} | {r['capacity']:>8} | {r['policy']:<6} | "
            f"{r['produced']:>8} | {r['consumed']:>8} | {r['dropped']:>7} | "
            f"{r['throughput_ips']:>20,.0f} | {r['avg_us']:>8.2f} | {r['p95_us']:>8.2f} | "
            f"{r['p99_us']:>8.2f} | {r['waits']:>5} |"
        )

    if args.csv_out:
        out_path = Path(args.csv_out)
        with out_path.open("w", newline="", encoding="utf-8") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
            writer.writeheader()
            writer.writerows(rows)
        print(f"\nSaved CSV summary to {out_path}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
