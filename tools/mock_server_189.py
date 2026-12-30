#!/usr/bin/env python3
"""Minimal Protocol 47 (Minecraft 1.8.9) test server for Milestone 2 & 3 verification."""

import argparse
import json
import math
import socket
import struct
import threading
import time
import zlib


def pack_varint(val: int) -> bytes:
    val &= 0xFFFFFFFF
    out = bytearray()
    while True:
        b = val & 0x7F
        val >>= 7
        if val:
            out.append(b | 0x80)
        else:
            out.append(b)
            break
    return bytes(out)


def pack_str(s: str) -> bytes:
    b = s.encode("utf-8")
    return pack_varint(len(b)) + b


def pack_pos(x: int, y: int, z: int) -> bytes:
    v = ((x & 0x3FFFFFF) << 38) | ((y & 0xFFF) << 26) | (z & 0x3FFFFFF)
    return struct.pack(">Q", v)


def _nbt_str(s: str) -> bytes:
    b = s.encode("utf-8")
    return struct.pack(">H", len(b)) + b


def pack_slot(item_id: int, count: int = 1, damage: int = 0,
              display_name: str = None, lore=None) -> bytes:
    if item_id < 0:
        return struct.pack(">h", -1)
    head = struct.pack(">hbh", item_id, count, damage)
    if not display_name and not lore:
        return head + b"\x00"
    disp = bytearray()
    if display_name:
        disp.extend(b"\x08" + _nbt_str("Name") + _nbt_str(display_name))
    if lore:
        disp.extend(b"\x09" + _nbt_str("Lore") + struct.pack(">Bi", 8, len(lore)))
        for line in lore:
            disp.extend(_nbt_str(line))
    root = b"\x0A\x00\x00" + b"\x0A" + _nbt_str("display") + bytes(disp) + b"\x00\x00"
    return head + root


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("Client disconnected")
        buf.extend(chunk)
    return bytes(buf)


def read_varint(sock: socket.socket) -> int:
    val = 0
    shift = 0
    while True:
        b = recv_exact(sock, 1)[0]
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            if val & 0x80000000:
                val -= 0x100000000
            return val
        shift += 7


def read_varint_buf(buf: bytes, pos: int):
    val = 0
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            if val & 0x80000000:
                val -= 0x100000000
            return val, pos
        shift += 7


def read_str_buf(buf: bytes, pos: int):
    ln, pos = read_varint_buf(buf, pos)
    return buf[pos:pos + ln].decode("utf-8", "replace"), pos + ln


def build_pvp_chunk_section(cx: int, cz: int, sy: int) -> bytearray:
    """Builds 16x16x16 uint16 LE block-state array (id<<4 | meta) for a test BedWars arena."""
    blocks = bytearray(4096 * 2)
    base_x = cx * 16
    base_z = cz * 16
    base_y = sy * 16

    def set_b(lx: int, ly: int, lz: int, bid: int, meta: int = 0):
        idx = ((ly * 16 + lz) * 16 + lx) * 2
        st = (bid << 4) | meta
        blocks[idx] = st & 0xFF
        blocks[idx + 1] = (st >> 8) & 0xFF

    for lz in range(16):
        wz = base_z + lz
        for lx in range(16):
            wx = base_x + lx
            r2 = wx * wx + wz * wz
            # Central mid island (y=60..63)
            if r2 <= 22 * 22:
                for wy in range(60, 63):
                    if base_y <= wy < base_y + 16:
                        set_b(lx, wy - base_y, lz, 1)  # stone
                if base_y <= 63 < base_y + 16:
                    set_b(lx, 63 - base_y, lz, 24 if r2 < 81 else 2)  # sandstone / grass
                if r2 <= 4:
                    for wy in range(64, 72):
                        if base_y <= wy < base_y + 16:
                            set_b(lx, wy - base_y, lz, 133 if wy == 71 else 155)  # emerald / quartz
                if 12 <= abs(wx) <= 14 and 12 <= abs(wz) <= 14:
                    for wy in range(64, 76):
                        if base_y <= wy < base_y + 16:
                            set_b(lx, wy - base_y, lz, 41 if wy == 75 else 49)  # gold / obsidian
            # Cardinal wool bridges
            if (abs(wz) <= 1 and 20 <= abs(wx) <= 84) or (abs(wx) <= 1 and 20 <= abs(wz) <= 84):
                if base_y <= 63 < base_y + 16:
                    meta = 14 if abs(wx) <= 1 else 11  # red / blue wool
                    set_b(lx, 63 - base_y, lz, 35, meta)
            # 4 team islands at +/- 64
            for (ix, iz, meta) in [(64, 0, 14), (-64, 0, 11), (0, 64, 4), (0, -64, 5)]:
                d2 = (wx - ix) ** 2 + (wz - iz) ** 2
                if d2 <= 9 * 9:
                    for wy in range(61, 63):
                        if base_y <= wy < base_y + 16:
                            set_b(lx, wy - base_y, lz, 1)
                    if base_y <= 63 < base_y + 16:
                        set_b(lx, 63 - base_y, lz, 2)
                    if d2 <= 12:
                        for wy in range(64, 67):
                            if base_y <= wy < base_y + 16:
                                set_b(lx, wy - base_y, lz, 35, meta)
    return blocks


def lobby_column(cx: int, cz: int) -> dict:
    """Dense decorated hub: rolling patterned ground, houses, pillars and trees. Returns {section_y: 8192 bytes}."""
    secs = {}

    def put(lx, wy, lz, bid, meta=0):
        sec = secs.setdefault(wy >> 4, bytearray(8192))
        struct.pack_into("<H", sec, (((wy & 15) << 8) | (lz << 4) | lx) * 2, (bid << 4) | meta)

    for lz in range(16):
        for lx in range(16):
            wx, wz = cx * 16 + lx, cz * 16 + lz
            h = 62 + int(2.2 * math.sin(wx * 0.11) + 2.2 * math.cos(wz * 0.13))
            if abs(wx) < 10 and abs(wz) < 10:
                h = 62
            for wy in range(48, h):
                put(lx, wy, lz, 1 if wy < h - 3 else 3)
            n = (wx * 73856093 ^ wz * 19349663) & 0xFFFF
            put(lx, h, lz, *((98, 0) if (wx % 12 < 3 or wz % 12 < 3) else (2, 0) if n % 5 else (159, n % 16)))
            bx, bz = wx % 24, wz % 24
            if (wx // 24 + wz // 24) % 2 and 6 <= bx <= 17 and 6 <= bz <= 17 and not (abs(wx) < 14 and abs(wz) < 14):
                wall = bx in (6, 17) or bz in (6, 17)
                for wy in range(h + 1, 78):
                    if wall:
                        glass = (wy % 5 in (2, 3)) and ((bx + bz) % 4 in (1, 2))
                        put(lx, wy, lz, *((20, 0) if glass else (35, (wx // 24 * 5 + wz // 24 * 3) % 16) if (wy + bx + bz) % 7 else (155, 0)))
                put(lx, 78 + min(bx - 6, 17 - bx, 3), lz, 45)
            elif n % 97 == 0 and not (abs(wx) < 12 and abs(wz) < 12):
                for wy in range(h + 1, h + 6):
                    put(lx, wy, lz, 17)
                for dy in range(3):
                    put(lx, h + 6 + dy, lz, 18)
            elif n % 23 == 1:
                put(lx, h + 1, lz, 31, 1)
    return {k: bytes(v) for k, v in secs.items()}


def build_lobby_payloads(radius: int) -> list:
    """S26 payloads of a few rows each, so no packet exceeds the protocol limit."""
    out = []
    for cz in range(-radius, radius + 1):
        cols, data = [], bytearray()
        for cx in range(-radius, radius + 1):
            secs = lobby_column(cx, cz)
            mask = 0
            for sy in sorted(secs):
                mask |= 1 << sy
                data.extend(secs[sy])
            data.extend(b"\xFF" * (len(secs) * 4096))
            data.extend(b"\x01" * 256)
            cols.append((cx, cz, mask))
        head = bytearray(b"\x01" + pack_varint(len(cols)))
        for c in cols:
            head.extend(struct.pack(">iiH", *c))
        out.append(bytes(head) + bytes(data))
    return out


def build_map_chunk_bulk_payload(radius: int) -> bytes:
    cols = []
    data_buf = bytearray()
    for cz in range(-radius, radius + 1):
        for cx in range(-radius, radius + 1):
            sec3 = build_pvp_chunk_section(cx, cz, 3)
            sec4 = build_pvp_chunk_section(cx, cz, 4)
            bitmask = 0
            col_blocks = bytearray()
            if any(sec3):
                bitmask |= (1 << 3)
                col_blocks.extend(sec3)
            if any(sec4):
                bitmask |= (1 << 4)
                col_blocks.extend(sec4)
            if bitmask == 0:
                bitmask = (1 << 3)
                col_blocks.extend(sec3)
            n_secs = bin(bitmask).count("1")
            cols.append((cx, cz, bitmask))
            data_buf.extend(col_blocks)
            data_buf.extend(b"\xFF" * (n_secs * 2048))  # block light
            data_buf.extend(b"\xFF" * (n_secs * 2048))  # sky light
            data_buf.extend(b"\x01" * 256)              # biomes

    out = bytearray()
    out.append(1)  # skyLightSent = true
    out.extend(pack_varint(len(cols)))
    for cx, cz, bm in cols:
        out.extend(struct.pack(">iiH", cx, cz, bm))
    out.extend(data_buf)
    return bytes(out)


class ClientSession:
    def __init__(self, conn: socket.socket, radius: int, lobby_players: int = -1, lobby_chunks=None):
        self.conn = conn
        self.lobby_players = lobby_players
        self.lobby_chunks = lobby_chunks
        self.radius = radius
        self.thr = -1
        self.tx_lock = threading.Lock()
        self.alive = True
        self.stats = {
            "keepalives": 0, "tx": 0, "flying": 0, "pos_moves": 0,
            "entity_actions": [], "last_pos": None, "chats": [], "brand": "",
            "held_changes": [], "uses": 0, "menu_clicks": [], "closes": [], "digs": [],
            "combat_seq": [],
        }

    def send_packet(self, pid: int, payload: bytes):
        inner = pack_varint(pid) + payload
        if self.thr < 0:
            pkt = pack_varint(len(inner)) + inner
        elif len(inner) < self.thr:
            body = pack_varint(0) + inner
            pkt = pack_varint(len(body)) + body
        else:
            comp = zlib.compress(inner, 1)
            body = pack_varint(len(inner)) + comp
            pkt = pack_varint(len(body)) + body
        with self.tx_lock:
            self.conn.sendall(pkt)

    def read_packet(self):
        plen = read_varint(self.conn)
        raw = recv_exact(self.conn, plen)
        if self.thr < 0:
            pid, pos = read_varint_buf(raw, 0)
            return pid, raw[pos:]
        dlen, pos = read_varint_buf(raw, 0)
        if dlen == 0:
            pid, pos2 = read_varint_buf(raw, pos)
            return pid, raw[pos2:]
        decomp = zlib.decompress(raw[pos:])
        pid, pos2 = read_varint_buf(decomp, 0)
        return pid, decomp[pos2:]

    def send_chat(self, text: str):
        js = json.dumps({"text": text})
        self.send_packet(0x02, pack_str(js) + b"\x00")

    def spawn_crowd(self):
        """Lobby players that never stop walking in circles around the hub, 20 updates per second."""
        n = self.lobby_players
        pos = {}
        for i in range(n):
            r, a = 3.0 + (i * 7 % 40), i * 2.399
            x, z = int(r * math.cos(a) * 32), int(r * math.sin(a) * 32)
            eid = 1000 + i
            uid = b"\x00" * 12 + struct.pack(">I", eid)
            self.send_packet(0x38, pack_varint(0) + pack_varint(1) + uid + pack_str(f"Lobby{i}") + pack_varint(0) +
                             pack_varint(0) + pack_varint(20) + b"\x00")
            self.send_packet(0x0C, pack_varint(eid) + uid + struct.pack(">iiibb", x, 63 * 32, z, i % 127, 0) +
                             struct.pack(">h", 276 if i % 2 else 0) + b"\x7f")
            for slot, item in ((1, 309), (2, 308), (3, 307), (4, 306)):
                if i % 3:
                    self.send_packet(0x04, pack_varint(eid) + struct.pack(">h", slot) + pack_slot(item, 1, 0))
            pos[eid] = a

        def walk():
            tick = 0
            while self.alive:
                time.sleep(0.05)
                tick += 1
                try:
                    for eid, a in pos.items():
                        t = a + tick * 0.08
                        self.send_packet(0x17, pack_varint(eid) + struct.pack(
                            ">bbbbb?", int(5 * math.cos(t)), 0, int(5 * math.sin(t)),
                            (int(t * 40.7) + 128) % 256 - 128, 0, True))
                except Exception:
                    return

        threading.Thread(target=walk, daemon=True).start()

    def run(self):
        try:
            pid, pl = self.read_packet()  # Handshake
            proto, pos = read_varint_buf(pl, 0)
            host, pos = read_str_buf(pl, pos)
            port = struct.unpack(">H", pl[pos:pos + 2])[0]
            next_state, _ = read_varint_buf(pl, pos + 2)
            if next_state == 1:
                self.read_packet()
                info = json.dumps({"version": {"name": "1.8.9", "protocol": 47}, "players": {"max": 100, "online": 1}})
                self.send_packet(0x00, pack_str(info))
                pid, pl = self.read_packet()
                self.send_packet(0x01, pl)
                return

            pid, pl = self.read_packet()  # LoginStart
            username, _ = read_str_buf(pl, 0)
            print(f"[mock] LoginStart user={username} proto={proto}")

            # Enable compression threshold 256
            self.send_packet(0x03, pack_varint(256))
            self.thr = 256

            # LoginSuccess
            self.send_packet(0x02, pack_str("00000000-0000-3000-8000-000000000001") + pack_str(username))

            # JoinGame
            self.send_packet(0x01, struct.pack(">iBbBB", 1, 0, 0, 1, 20) + pack_str("default") + b"\x00")
            # Stream PvP arena chunks (S26 MapChunkBulk)
            if self.lobby_chunks:
                for pl_chunk in self.lobby_chunks:
                    self.send_packet(0x26, pl_chunk)
                self.send_packet(0x08, struct.pack(">dddffB", 0.5, 63.0, -8.5, 0.0, 5.0, 0))
                self.spawn_crowd()
            else:
                self.send_packet(0x26, build_map_chunk_bulk_payload(self.radius))
                # PosLook (spawn overlooking mid)
                self.send_packet(0x08, struct.pack(">dddffB", 0.5, 66.0, -24.5, 0.0, 12.0, 0))
            # Send S32 ConfirmTransaction (unaccepted -> client must reply C0F)
            self.send_packet(0x32, struct.pack(">bhB", 0, 101, 0))
            # Send hotbar items (Compass "Game Selector" in slot 36, Diamond Sword 37, Gapples 38)
            self.send_packet(0x09, struct.pack(">b", 0))
            self.send_packet(0x2F, struct.pack(">bh", 0, 36) + pack_slot(345, 1, 0, "§aGame Selector", ["§7Right-click to open menu"]))
            self.send_packet(0x2F, struct.pack(">bh", 0, 37) + pack_slot(276, 1, 0, "§bPvP Sword"))
            self.send_packet(0x2F, struct.pack(">bh", 0, 38) + pack_slot(322, 8, 0, "§eGolden Apple"))
            # Send M7 Tab list (S38 + S47), Scoreboard Sidebar/Team (S3B..S3E), ActionBar (S02 pos=2)
            self_uuid = b"\x00" * 6 + b"\x30\x00\x80\x00" + b"\x00" * 5 + b"\x01"
            bot_uuid = b"\x00" * 15 + b"\x02"
            tab_pl = bytearray(pack_varint(0) + pack_varint(2))
            for u_b, uname, ping in [(self_uuid, username, 12), (bot_uuid, "BotPvP", 24)]:
                tab_pl.extend(u_b + pack_str(uname) + pack_varint(0) + pack_varint(0) + pack_varint(ping) + b"\x00")
            self.send_packet(0x38, bytes(tab_pl))
            self.send_packet(0x47, pack_str(json.dumps({"text": "SlipperSteve Arena"})) + pack_str(json.dumps({"text": "1.8.9 PvP"})))
            self.send_packet(0x3B, pack_str("pvp") + struct.pack(">b", 0) + pack_str("§eSLIPPER PVP") + pack_str("integer"))
            self.send_packet(0x3D, struct.pack(">b", 1) + pack_str("pvp"))
            self.send_packet(0x3E, pack_str("red") + struct.pack(">b", 0) + pack_str("Red") + pack_str("§c[RED] ") + pack_str("") + struct.pack(">b", 1) + pack_str("always") + struct.pack(">b", 12) + pack_varint(1) + pack_str("BotPvP"))
            self.send_packet(0x3C, pack_str("Mode: Duels") + pack_varint(0) + pack_str("pvp") + pack_varint(2))
            self.send_packet(0x3C, pack_str("Kills: 3") + pack_varint(0) + pack_str("pvp") + pack_varint(1))
            self.send_packet(0x02, pack_str(json.dumps({"text": "Combat Ready"})) + b"\x02")
            # Spawn opponent BotPvP (eid=200) 2.3 blocks in front + Zombie (eid=201)
            bx, by, bz = int(round(0.5 * 32)), int(round(66.0 * 32)), int(round(-22.2 * 32))
            self.send_packet(0x0C, pack_varint(200) + bot_uuid + struct.pack(">iiibb", bx, by, bz, -128, 0) + struct.pack(">h", 276) + b"\x7f")
            self.send_packet(0x04, pack_varint(200) + struct.pack(">h", 3) + pack_slot(311, 1, 0))
            zx, zy, zz = int(round(4.0 * 32)), int(round(66.0 * 32)), int(round(-20.0 * 32))
            self.send_packet(0x0F, pack_varint(201) + struct.pack(">Biiibbbhhh", 54, zx, zy, zz, 0, 0, 0, 0, 0, 0) + b"\x7f")
            self.send_chat("Welcome to Mock189! Type /register or /login or /switch.")

            def keepalive_loop():
                ka = 1
                while self.alive:
                    time.sleep(1.0)
                    if not self.alive:
                        break
                    try:
                        self.send_packet(0x00, pack_varint(ka))
                        ka += 1
                    except Exception:
                        break

            threading.Thread(target=keepalive_loop, daemon=True).start()

            while self.alive:
                pid, pl = self.read_packet()
                if pid == 0x00:
                    self.stats["keepalives"] += 1
                elif pid == 0x02:
                    tgt, p2 = read_varint_buf(pl, 0)
                    act, _ = read_varint_buf(pl, p2)
                    self.stats["combat_seq"].append(("C02", tgt, act))
                    if tgt == 200 and act == 1:
                        self.send_packet(0x1A, struct.pack(">ib", 200, 2))
                        self.send_packet(0x15, pack_varint(200) + struct.pack(">bbb?", 0, 8, 12, False))
                        self.send_chat("Hit BotPvP!")
                elif pid == 0x03:
                    self.stats["flying"] += 1
                elif pid == 0x04:
                    self.stats["flying"] += 1
                    self.stats["pos_moves"] += 1
                    x, y, z = struct.unpack(">ddd", pl[:24])
                    self.stats["last_pos"] = (round(x, 2), round(y, 2), round(z, 2))
                elif pid == 0x05:
                    self.stats["flying"] += 1
                elif pid == 0x06:
                    self.stats["flying"] += 1
                    x, y, z = struct.unpack(">ddd", pl[:24])
                    self.stats["last_pos"] = (round(x, 2), round(y, 2), round(z, 2))
                elif pid == 0x07:
                    st_val, _ = read_varint_buf(pl, 0)
                    self.stats["digs"].append(st_val)
                elif pid == 0x08:
                    self.stats["uses"] += 1
                    slots = [pack_slot(-1) for _ in range(27)]
                    slots[11] = pack_slot(355, 1, 14, "§cBedWars", ["§7Click to join Arena-1!"])
                    slots[15] = pack_slot(368, 1, 0, "§bSkyWars", ["§7Solo Insane"])
                    self.send_packet(0x2D, b"\x01" + pack_str("minecraft:chest") + pack_str(json.dumps({"text": "Server Menu"})) + b"\x1B")
                    self.send_packet(0x30, struct.pack(">Bh", 1, len(slots)) + b"".join(slots))
                elif pid == 0x09:
                    held = struct.unpack(">h", pl[:2])[0]
                    self.stats["held_changes"].append(held)
                elif pid == 0x0A:
                    self.stats["combat_seq"].append(("C0A",))
                elif pid == 0x0D:
                    self.stats["closes"].append(pl[0])
                elif pid == 0x0E:
                    wid, slot, btn, action, mode = struct.unpack(">Bhbhb", pl[:7])
                    item_id = struct.unpack(">h", pl[7:9])[0]
                    self.stats["menu_clicks"].append((wid, slot, btn, action, mode, item_id))
                    if wid == 1 and slot == 11:
                        self.send_packet(0x2E, struct.pack(">B", 1))
                        self.send_packet(0x07, struct.pack(">iBB", 1, 0, 0) + pack_str("default"))
                        self.send_packet(0x07, struct.pack(">iBB", 0, 0, 0) + pack_str("default"))
                        self.send_packet(0x26, build_map_chunk_bulk_payload(self.radius))
                        self.send_packet(0x08, struct.pack(">dddffB", 0.5, 68.0, 20.5, 180.0, 10.0, 0))
                        self.send_packet(0x2F, struct.pack(">bh", 0, 36) + pack_slot(267, 1, 0, "§fArena Sword"))
                        self.send_chat("Joined BedWars!")
                elif pid == 0x0B:
                    eid, p2 = read_varint_buf(pl, 0)
                    act, _ = read_varint_buf(pl, p2)
                    self.stats["entity_actions"].append(act)
                elif pid == 0x0F:
                    self.stats["tx"] += 1
                elif pid == 0x17:
                    ch, pos = read_str_buf(pl, 0)
                    if ch == "MC|Brand":
                        brand, _ = read_str_buf(pl, pos)
                        self.stats["brand"] = brand
                elif pid == 0x01:
                    msg, _ = read_str_buf(pl, 0)
                    self.stats["chats"].append(msg)
                    if msg.startswith("/register"):
                        self.send_chat("Registered successfully!")
                    elif msg.startswith("/login"):
                        self.send_chat("Logged in successfully!")
                    elif msg.startswith("/switch"):
                        # Simulate BungeeCord/Velocity server switch
                        self.send_packet(0x07, struct.pack(">iBB", 1, 1, 0) + pack_str("default"))
                        self.send_packet(0x07, struct.pack(">iBB", 0, 1, 0) + pack_str("default"))
                        self.send_packet(0x26, build_map_chunk_bulk_payload(self.radius))
                        self.send_packet(0x08, struct.pack(">dddffB", 0.5, 68.0, 20.5, 180.0, 10.0, 0))
                        self.send_chat("Switched to Arena-1!")
                        # Also send dynamic S23 BlockChange
                        self.send_packet(0x23, pack_pos(0, 74, 0) + pack_varint((41 << 4) | 0))
                elif pid == 0x14:
                    txt, _ = read_str_buf(pl, 0)
                    matches = [m for m in ["/login", "/register", "/switch", "/server"] if m.startswith(txt)]
                    payload = bytearray(pack_varint(len(matches)))
                    for m in matches:
                        payload.extend(pack_str(m))
                    self.send_packet(0x3A, bytes(payload))
        except EOFError:
            pass
        finally:
            self.alive = False
            print(f"[mock] Session ended stats={self.stats}")
            self.conn.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=25569)
    ap.add_argument("--chunks", type=int, default=8)
    ap.add_argument("--once", action="store_true")
    ap.add_argument("--lobby", type=int, default=-1, metavar="PLAYERS",
                    help="serve a dense decorated hub with this many walking players")
    args = ap.parse_args()
    lobby = build_lobby_payloads(args.chunks) if args.lobby >= 0 else None

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((args.host, args.port))
    srv.listen(8)
    print(f"[mock] Listening on {args.host}:{args.port} (chunks={args.chunks})", flush=True)

    while True:
        conn, _ = srv.accept()
        sess = ClientSession(conn, args.chunks, args.lobby, lobby)
        if args.once:
            sess.run()
            break
        threading.Thread(target=sess.run, daemon=True).start()


if __name__ == "__main__":
    main()
