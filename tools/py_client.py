#!/usr/bin/env python3
"""BattleServer 联调与协议测试客户端（Python）。

使用方式：
  1. 先生成 Python Protobuf 代码（只需执行一次）：
       powershell -File tools/gen_py_proto.ps1
  2. 自动化场景测试（对应 Phase 2 验收）：
       python tools/py_client.py --scenario sticky   # 粘包：一次发送 20 个拼接心跳包
       python tools/py_client.py --scenario half     # 半包：逐字节慢速发送心跳包
       python tools/py_client.py --scenario multi50  # 50 并发连接发送心跳后全关闭
  3. 交互模式：
       python tools/py_client.py --host 127.0.0.1 --port 9000
"""

import argparse
import os
import socket
import struct
import sys
import threading
import time

# 将 tools/gen 加入模块搜索路径，导入生成的 battle_pb2
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
GEN_DIR = os.path.join(SCRIPT_DIR, "gen")
if GEN_DIR not in sys.path:
    sys.path.insert(0, GEN_DIR)

try:
    import battle_pb2
except ImportError as exc:
    print(f"[ERROR] Failed to import battle_pb2 from {GEN_DIR}: {exc}")
    print("Please run: powershell -File tools/gen_py_proto.ps1")
    sys.exit(1)


# 帧头格式：!IH 表示网络字节序（Big-Endian）4 字节 uint32 + 2 字节 uint16
HEADER_STRUCT = struct.Struct("!IH")


def encode_packet(msg_id: int, msg) -> bytes:
    """将 Protobuf 消息编码为 [4B body_len][2B msg_id][body] 二进制帧。"""
    body = msg.SerializeToString() if msg is not None else b""
    return HEADER_STRUCT.pack(len(body), msg_id) + body


class StreamDecoder:
    """Python 版流式拆包器，逻辑与 C++ PacketDecoder 完全一致。"""

    def __init__(self) -> None:
        self._buf = bytearray()

    def feed(self, data: bytes) -> None:
        self._buf.extend(data)

    def next_packet(self):
        if len(self._buf) < HEADER_STRUCT.size:
            return None
        body_len, msg_id = HEADER_STRUCT.unpack_from(self._buf, 0)
        total = HEADER_STRUCT.size + body_len
        if len(self._buf) < total:
            return None
        body = bytes(self._buf[HEADER_STRUCT.size:total])
        del self._buf[:total]
        return msg_id, body


def recv_one_packet(sock: socket.socket, decoder: StreamDecoder, timeout: float = 5.0):
    sock.settimeout(timeout)
    while True:
        pkt = decoder.next_packet()
        if pkt is not None:
            return pkt
        chunk = sock.recv(4096)
        if not chunk:
            raise ConnectionError("Server closed connection")
        decoder.feed(chunk)


def run_sticky_scenario(host: str, port: int) -> None:
    """粘包测试：将 20 个心跳包拼成一坨字节流一次 sendall 发给服务端。"""
    count = 20
    payloads = []
    base_ts = int(time.time() * 1000)
    for i in range(count):
        req = battle_pb2.C2SHeartbeat(client_time_ms=base_ts + i)
        payloads.append(encode_packet(battle_pb2.C2S_HEARTBEAT, req))

    with socket.create_connection((host, port), timeout=5.0) as sock:
        sock.sendall(b"".join(payloads))
        dec = StreamDecoder()
        for i in range(count):
            msg_id, body = recv_one_packet(sock, dec)
            assert msg_id == battle_pb2.S2C_HEARTBEAT, f"unexpected msg_id={msg_id}"
            resp = battle_pb2.S2CHeartbeat()
            resp.ParseFromString(body)
            assert resp.client_time_ms == base_ts + i, "client_time_ms mismatch"
    print(f"[PASS] sticky scenario: {count}/{count} heartbeats echoed accurately.")


def run_half_scenario(host: str, port: int) -> None:
    """半包测试：将一个完整心跳包拆成每次 1 字节发送，验证服务端等待重组。"""
    ts = int(time.time() * 1000)
    req = battle_pb2.C2SHeartbeat(client_time_ms=ts)
    raw = encode_packet(battle_pb2.C2S_HEARTBEAT, req)

    with socket.create_connection((host, port), timeout=5.0) as sock:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for b in raw:
            sock.sendall(bytes([b]))
            time.sleep(0.002)
        dec = StreamDecoder()
        msg_id, body = recv_one_packet(sock, dec)
        assert msg_id == battle_pb2.S2C_HEARTBEAT
        resp = battle_pb2.S2CHeartbeat()
        resp.ParseFromString(body)
        assert resp.client_time_ms == ts
    print(f"[PASS] half-packet scenario: {len(raw)} single-byte sends echoed accurately.")


def run_multi50_scenario(host: str, port: int) -> None:
    """并发连接测试：同时建立 50 条连接发心跳验证后全部关闭。"""
    num_clients = 50
    errors = []
    sockets = []

    for i in range(num_clients):
        s = socket.create_connection((host, port), timeout=5.0)
        sockets.append(s)

    def worker(idx: int, s: socket.socket) -> None:
        try:
            ts = int(time.time() * 1000) + idx
            req = battle_pb2.C2SHeartbeat(client_time_ms=ts)
            s.sendall(encode_packet(battle_pb2.C2S_HEARTBEAT, req))
            dec = StreamDecoder()
            msg_id, body = recv_one_packet(s, dec)
            assert msg_id == battle_pb2.S2C_HEARTBEAT
            resp = battle_pb2.S2CHeartbeat()
            resp.ParseFromString(body)
            assert resp.client_time_ms == ts
        except Exception as exc:
            errors.append((idx, str(exc)))

    threads = [threading.Thread(target=worker, args=(i, s)) for i, s in enumerate(sockets)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    for s in sockets:
        s.close()

    if errors:
        raise RuntimeError(f"multi50 failed with {len(errors)} errors: {errors[:3]}")
    print(f"[PASS] multi50 scenario: {num_clients} concurrent connections echoed and closed.")


def run_match_pair_scenario(host: str, port: int) -> None:
    """Phase 3 验收：两个客户端加入匹配 -> 收到 S2C_MATCH_SUCCESS -> 统计 25 帧快照间隔均值 ~50ms 且 tick 连续。"""
    s1 = socket.create_connection((host, port), timeout=5.0)
    s2 = socket.create_connection((host, port), timeout=5.0)
    try:
        s1.sendall(encode_packet(battle_pb2.C2S_JOIN_MATCH, battle_pb2.C2SJoinMatch(player_name="Py1")))
        s2.sendall(encode_packet(battle_pb2.C2S_JOIN_MATCH, battle_pb2.C2SJoinMatch(player_name="Py2")))

        dec1, dec2 = StreamDecoder(), StreamDecoder()
        mid1, body1 = recv_one_packet(s1, dec1)
        mid2, body2 = recv_one_packet(s2, dec2)
        assert mid1 == battle_pb2.S2C_MATCH_SUCCESS and mid2 == battle_pb2.S2C_MATCH_SUCCESS

        m1 = battle_pb2.S2CMatchSuccess()
        m1.ParseFromString(body1)
        m2 = battle_pb2.S2CMatchSuccess()
        m2.ParseFromString(body2)
        assert m1.room_id == m2.room_id and m1.your_player_id != m2.your_player_id

        # 发送一条输入并接收 25 帧快照，统计相邻到达间隔
        inp = battle_pb2.C2SPlayerInput(
            seq=1,
            move_dir=battle_pb2.Vec2(x=1.0, y=0.0),
            aim_dir=battle_pb2.Vec2(x=1.0, y=0.0),
            is_fire=False,
        )
        s1.sendall(encode_packet(battle_pb2.C2S_PLAYER_INPUT, inp))

        timestamps = []
        ticks = []
        for _ in range(25):
            mid, body = recv_one_packet(s1, dec1)
            assert mid == battle_pb2.S2C_WORLD_SNAPSHOT
            snap = battle_pb2.S2CWorldSnapshot()
            snap.ParseFromString(body)
            timestamps.append(time.perf_counter())
            ticks.append(snap.server_tick)

        # 检查 server_tick 严格连续
        for i in range(1, len(ticks)):
            assert ticks[i] == ticks[i - 1] + 1, f"tick gap: {ticks[i-1]} -> {ticks[i]}"

        intervals_ms = [(timestamps[i] - timestamps[i - 1]) * 1000.0 for i in range(1, len(timestamps))]
        avg_ms = sum(intervals_ms) / len(intervals_ms)
        assert 45.0 <= avg_ms <= 55.0, f"avg snapshot interval out of range: {avg_ms:.2f}ms"
        print(
            f"[PASS] match_pair scenario: room={m1.room_id}, "
            f"ticks={ticks[0]}..{ticks[-1]} continuous, avg_interval={avg_ms:.2f}ms"
        )
    finally:
        s1.close()
        s2.close()


def run_interactive(host: str, port: int) -> None:
    """简易交互模式：输入 hb 发送心跳，输入 quit 退出。"""
    sock = socket.create_connection((host, port), timeout=5.0)
    print(f"Connected to {host}:{port}. Commands: hb | quit")

    def reader() -> None:
        dec = StreamDecoder()
        try:
            while True:
                chunk = sock.recv(4096)
                if not chunk:
                    print("\n[Disconnected by server]")
                    break
                dec.feed(chunk)
                while True:
                    pkt = dec.next_packet()
                    if pkt is None:
                        break
                    msg_id, body = pkt
                    if msg_id == battle_pb2.S2C_HEARTBEAT:
                        resp = battle_pb2.S2CHeartbeat()
                        resp.ParseFromString(body)
                        rtt = int(time.time() * 1000) - resp.client_time_ms
                        print(f"[S2C_HEARTBEAT] server_ms={resp.server_time_ms}, rtt={rtt}ms")
                    else:
                        print(f"[MSG {msg_id}] len={len(body)}")
        except OSError:
            pass

    t = threading.Thread(target=reader, daemon=True)
    t.start()

    try:
        while True:
            cmd = input("> ").strip().lower()
            if cmd in ("quit", "exit", "q"):
                break
            if cmd in ("hb", "heartbeat", ""):
                req = battle_pb2.C2SHeartbeat(client_time_ms=int(time.time() * 1000))
                sock.sendall(encode_packet(battle_pb2.C2S_HEARTBEAT, req))
            else:
                print("Unknown command. Try: hb | quit")
    finally:
        sock.close()


def main() -> None:
    parser = argparse.ArgumentParser(description="BattleServer Python test client")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9000)
    parser.add_argument(
        "--scenario",
        choices=["interactive", "sticky", "half", "multi50", "match_pair"],
        default="interactive",
    )
    args = parser.parse_args()

    if args.scenario == "sticky":
        run_sticky_scenario(args.host, args.port)
    elif args.scenario == "half":
        run_half_scenario(args.host, args.port)
    elif args.scenario == "multi50":
        run_multi50_scenario(args.host, args.port)
    elif args.scenario == "match_pair":
        run_match_pair_scenario(args.host, args.port)
    else:
        run_interactive(args.host, args.port)


if __name__ == "__main__":
    main()
