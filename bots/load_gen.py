#!/usr/bin/env python3
"""Market-maker, taker bot, and HTTP load generator for lob_server."""

import argparse
import http.client
import json
import random
import signal
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor


def parse_host_port(url: str) -> tuple[str, int]:
    cleaned = url.replace("http://", "").replace("https://", "").rstrip("/")
    if ":" in cleaned:
        host, port_s = cleaned.split(":", 1)
        return host, int(port_s)
    return cleaned, 8080


class KeepAliveClient:
    def __init__(self, host: str, port: int, timeout: float = 5.0):
        self.host = host
        self.port = port
        self.timeout = timeout
        self.conn = http.client.HTTPConnection(host, port, timeout=timeout)

    def _request(self, method: str, path: str, body: dict | None = None) -> tuple[int, dict]:
        payload = json.dumps(body).encode() if body is not None else None
        headers = {"Content-Type": "application/json", "Connection": "keep-alive"} if payload else {"Connection": "keep-alive"}
        try:
            self.conn.request(method, path, body=payload, headers=headers)
            resp = self.conn.getresponse()
            raw = resp.read()
            return resp.status, (json.loads(raw.decode()) if raw else {})
        except Exception:
            self.conn.close()
            self.conn = http.client.HTTPConnection(self.host, self.port, timeout=self.timeout)
            self.conn.request(method, path, body=payload, headers=headers)
            resp = self.conn.getresponse()
            raw = resp.read()
            return resp.status, (json.loads(raw.decode()) if raw else {})

    def post_order(self, side: str, order_type: str, quantity: int, price: int | None = None) -> tuple[int, dict]:
        body: dict = {"side": side, "type": order_type, "quantity": quantity}
        if price is not None:
            body["price"] = price
        return self._request("POST", "/orders", body)

    def cancel_order(self, order_id: int) -> tuple[int, dict]:
        return self._request("DELETE", f"/orders/{order_id}")

    def get_json(self, path: str) -> tuple[int, dict]:
        return self._request("GET", path)

    def close(self) -> None:
        self.conn.close()


def percentile(sorted_vals: list[float], p: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = min(len(sorted_vals) - 1, int(p * len(sorted_vals)))
    return sorted_vals[idx]


def run_benchmark(host: str, port: int, total_orders: int, workers: int) -> None:
    per_worker = total_orders // workers
    remainder = total_orders % workers

    def worker_fn(worker_idx: int, count: int) -> tuple[list[float], int, int]:
        rng = random.Random(2026 + worker_idx)
        client = KeepAliveClient(host, port)
        latencies_us: list[float] = []
        active_ids: list[int] = []
        ok_count = 0
        err_count = 0
        mid = 10000

        try:
            for i in range(count):
                roll = rng.randint(0, 99)
                side = "buy" if rng.randint(0, 1) == 0 else "sell"

                t0 = time.perf_counter_ns()
                if roll < 20 and active_ids:
                    idx = rng.randrange(len(active_ids))
                    target_id = active_ids[idx]
                    active_ids[idx] = active_ids[-1]
                    active_ids.pop()
                    status, _ = client.cancel_order(target_id)
                    ok = status in (200, 404)
                elif roll < 30:
                    status, _ = client.post_order(side, "market", rng.randint(1, 25))
                    ok = status == 201
                else:
                    price = max(100, mid + rng.randint(-12, 12))
                    status, data = client.post_order(side, "limit", rng.randint(1, 40), price)
                    ok = status == 201
                    if ok and data.get("remaining", 0) > 0:
                        active_ids.append(data["order_id"])
                t1 = time.perf_counter_ns()

                latencies_us.append((t1 - t0) / 1000.0)
                if ok:
                    ok_count += 1
                else:
                    err_count += 1

                if i % 200 == 0:
                    mid = max(500, mid + rng.choice((-1, 0, 1)))
        finally:
            client.close()
        return latencies_us, ok_count, err_count

    wall_t0 = time.perf_counter()
    all_latencies: list[float] = []
    total_ok = 0
    total_err = 0

    with ThreadPoolExecutor(max_workers=workers) as pool:
        futures = [
            pool.submit(worker_fn, w, per_worker + (1 if w < remainder else 0))
            for w in range(workers)
        ]
        for fut in futures:
            lats, ok, err = fut.result()
            all_latencies.extend(lats)
            total_ok += ok
            total_err += err

    wall_elapsed = time.perf_counter() - wall_t0
    all_latencies.sort()

    probe = KeepAliveClient(host, port)
    _, metrics = probe.get_json("/metrics")
    probe.close()

    throughput = total_ok / wall_elapsed if wall_elapsed > 0 else 0.0
    p50 = percentile(all_latencies, 0.50)
    p95 = percentile(all_latencies, 0.95)
    p99 = percentile(all_latencies, 0.99)
    srv_lat = metrics.get("latency_us", {})

    print("\n=== HTTP End-to-End Benchmark Results ===")
    print(f"Workers:        {workers}")
    print(f"Total Ops:      {total_ok} ok / {total_err} err in {wall_elapsed:.3f} s")
    print(f"Throughput:     {throughput:,.0f} req/s")
    print(f"Client Latency: p50={p50:.1f} us | p95={p95:.1f} us | p99={p99:.1f} us")
    print(
        f"Server Engine:  p50={srv_lat.get('p50', 0):.1f} us | "
        f"p95={srv_lat.get('p95', 0):.1f} us | p99={srv_lat.get('p99', 0):.1f} us | "
        f"trades={metrics.get('total_trades', 0)} | active={metrics.get('active_orders', 0)}"
    )


def run_demo(host: str, port: int, rate_hz: float, duration: float) -> None:
    stop_event = threading.Event()

    def handle_sig(_signum, _frame):
        stop_event.set()

    signal.signal(signal.SIGINT, handle_sig)
    signal.signal(signal.SIGTERM, handle_sig)

    mid_price = [10000]
    mid_lock = threading.Lock()
    stats = {"mm_quotes": 0, "mm_cancels": 0, "taker_orders": 0, "trades": 0}

    def market_maker():
        rng = random.Random(101)
        client = KeepAliveClient(host, port)
        resting_ids: list[int] = []
        try:
            while not stop_event.is_set():
                with mid_lock:
                    # Gentle mean-reverting random walk around 10000
                    drift = rng.choices([-2, -1, 0, 1, 2], weights=[10, 25, 30, 25, 10])[0]
                    mid_price[0] = max(9000, min(11000, mid_price[0] + drift))
                    mid = mid_price[0]

                # Cancel oldest quotes so book depth stays clean & realistic
                while len(resting_ids) > 24:
                    oid = resting_ids.pop(0)
                    client.cancel_order(oid)
                    stats["mm_cancels"] += 1

                # Quote 5 bid levels and 5 ask levels around mid
                for lvl in range(1, 6):
                    for side, px in (("buy", mid - lvl), ("sell", mid + lvl)):
                        status, data = client.post_order(side, "limit", rng.randint(5, 35), px)
                        if status == 201:
                            stats["mm_quotes"] += 1
                            stats["trades"] += len(data.get("trades", []))
                            if data.get("remaining", 0) > 0:
                                resting_ids.append(data["order_id"])

                stop_event.wait(0.25)
        finally:
            client.close()

    def taker():
        rng = random.Random(202)
        client = KeepAliveClient(host, port)
        sleep_s = 1.0 / max(1.0, rate_hz)
        try:
            while not stop_event.is_set():
                with mid_lock:
                    mid = mid_price[0]
                side = "buy" if rng.randint(0, 1) == 0 else "sell"
                if rng.random() < 0.35:
                    status, data = client.post_order(side, "market", rng.randint(2, 20))
                else:
                    # Aggressive limit crossing 0..3 ticks through mid
                    offset = rng.randint(0, 3)
                    px = (mid + offset) if side == "buy" else (mid - offset)
                    status, data = client.post_order(side, "limit", rng.randint(2, 25), max(100, px))
                if status == 201:
                    stats["taker_orders"] += 1
                    stats["trades"] += len(data.get("trades", []))
                stop_event.wait(sleep_s)
        finally:
            client.close()

    t_mm = threading.Thread(target=market_maker, daemon=True)
    t_tk = threading.Thread(target=taker, daemon=True)
    t_mm.start()
    t_tk.start()

    print(f"[demo] Market-maker + taker running against http://{host}:{port} (Ctrl+C to stop)")
    start = time.time()
    try:
        while not stop_event.is_set():
            if duration > 0 and (time.time() - start) >= duration:
                stop_event.set()
                break
            time.sleep(1.0)
            with mid_lock:
                mid = mid_price[0]
            print(
                f"  mid={mid} | mm_quotes={stats['mm_quotes']} | "
                f"mm_cancels={stats['mm_cancels']} | takers={stats['taker_orders']} | trades={stats['trades']}"
            )
    finally:
        stop_event.set()
        t_mm.join(timeout=2)
        t_tk.join(timeout=2)


def main() -> None:
    parser = argparse.ArgumentParser(description="LOB Exchange Bot & Load Generator")
    parser.add_argument("--url", default="http://127.0.0.1:8080", help="Server base URL")
    parser.add_argument("--mode", choices=["demo", "bench"], default="demo")
    parser.add_argument("--orders", type=int, default=10000, help="Total ops for bench mode")
    parser.add_argument("--workers", type=int, default=8, help="Concurrent HTTP clients for bench mode")
    parser.add_argument("--rate", type=float, default=20.0, help="Taker orders/sec in demo mode")
    parser.add_argument("--duration", type=float, default=0.0, help="Seconds to run demo (0 = forever)")
    args = parser.parse_args()

    host, port = parse_host_port(args.url)
    if args.mode == "bench":
        run_benchmark(host, port, args.orders, args.workers)
    else:
        run_demo(host, port, args.rate, args.duration)


if __name__ == "__main__":
    main()
