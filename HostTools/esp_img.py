#!/usr/bin/env python3
"""
Pure-Python FAT32 EFI System Partition image pack/sync helper (zero dependencies).
Replaces QEMU vvfat (fat:rw:) to eliminate g_assert/abort crashes (0x40000015)
on frequent file create/overwrite/delete/grow workloads.

Usage:
  esp_img.py pack <src_dir> <img_path> [--size-mb 64]
  esp_img.py sync <img_path> <dst_dir>
"""

import argparse
import os
import struct
import sys
import time

SECTOR_SIZE = 512
PART_START_LBA = 2048
RSVD_SECTORS = 32
NUM_FATS = 2
FAT32_EOC = 0x0FFFFFFF
FAT32_MASK = 0x0FFFFFFF

SKIP_FILENAMES = {"ovmf_vars_run.fd"}

VALID_SFN_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^_`{}~")


def dos_datetime(ts: float | None = None) -> tuple[int, int]:
    t = time.gmtime(ts if ts is not None else time.time())
    year = min(max(t.tm_year, 1980), 2107)
    dos_time = ((t.tm_hour & 0x1F) << 11) | ((t.tm_min & 0x3F) << 5) | ((t.tm_sec // 2) & 0x1F)
    dos_date = (((year - 1980) & 0x7F) << 9) | ((t.tm_mon & 0x0F) << 5) | (t.tm_mday & 0x1F)
    return dos_time, dos_date


def sfn_checksum(sfn11: bytes) -> int:
    s = 0
    for b in sfn11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def is_exact_sfn(name: str) -> bool:
    if name in (".", ".."):
        return False
    if any(ch != ch.upper() for ch in name if ch.isalpha()):
        return False
    if name.count(".") > 1 or name.startswith(".") or name.endswith("."):
        return False
    if "." in name:
        stem, ext = name.split(".", 1)
    else:
        stem, ext = name, ""
    if not (1 <= len(stem) <= 8) or len(ext) > 3:
        return False
    return all(ch in VALID_SFN_CHARS for ch in stem) and all(ch in VALID_SFN_CHARS for ch in ext)


def sanitize_sfn_part(s: str) -> str:
    out = []
    for ch in s.upper():
        if ch in VALID_SFN_CHARS:
            out.append(ch)
        elif ch == " ":
            continue
        else:
            out.append("_")
    return "".join(out)


def make_short_name(name: str, used: set[bytes]) -> tuple[bytes, bool]:
    """Return (11-byte FAT 8.3 name, needs_lfn)."""
    if is_exact_sfn(name):
        if "." in name:
            stem, ext = name.split(".", 1)
        else:
            stem, ext = name, ""
        sfn = (stem.ljust(8) + ext.ljust(3)).encode("ascii")
        if sfn not in used:
            used.add(sfn)
            return sfn, False

    if "." in name and not name.startswith("."):
        raw_stem, raw_ext = name.rsplit(".", 1)
    else:
        raw_stem, raw_ext = name, ""
    stem = sanitize_sfn_part(raw_stem) or "FILE"
    ext = sanitize_sfn_part(raw_ext)[:3]

    # Try plain uppercase if it fits cleanly (still emit LFN if case/chars differed)
    if len(stem) <= 8:
        cand = (stem.ljust(8) + ext.ljust(3)).encode("ascii")
        if cand not in used:
            used.add(cand)
            return cand, True

    for n in range(1, 999999):
        suffix = f"~{n}"
        base = stem[: 8 - len(suffix)] + suffix
        cand = (base.ljust(8) + ext.ljust(3)).encode("ascii")
        if cand not in used:
            used.add(cand)
            return cand, True

    raise RuntimeError(f"Cannot generate unique 8.3 name for {name!r}")


def encode_lfn_entries(name: str, sfn11: bytes) -> bytes:
    chk = sfn_checksum(sfn11)
    # Encode as UCS-2LE (replace non-BMP safely with '?')
    units = []
    for ch in name:
        cp = ord(ch)
        units.append(cp if cp <= 0xFFFF else ord("?"))
    n_entries = (len(units) + 12) // 13
    entries = []
    for seq in range(n_entries, 0, -1):
        start = (seq - 1) * 13
        chunk = units[start : start + 13]
        if len(chunk) < 13:
            chunk = chunk + [0x0000] + [0xFFFF] * (12 - len(chunk))
        ord_byte = seq | (0x40 if seq == n_entries else 0x00)
        b = struct.pack(
            "<B5HBBB6HH2H",
            ord_byte,
            chunk[0], chunk[1], chunk[2], chunk[3], chunk[4],
            0x0F,
            0x00,
            chk,
            chunk[5], chunk[6], chunk[7], chunk[8], chunk[9], chunk[10],
            0x0000,
            chunk[11], chunk[12],
        )
        entries.append(b)
    return b"".join(entries)


def make_dirent(sfn11: bytes, attr: int, first_clus: int, size: int, ts: float | None = None) -> bytes:
    dtime, ddate = dos_datetime(ts)
    return struct.pack(
        "<11sBBBHHHHHHHL",
        sfn11,
        attr,
        0,       # NTRes
        0,       # CrtTimeTenth
        dtime,
        ddate,
        ddate,   # LstAccDate
        (first_clus >> 16) & 0xFFFF,
        dtime,
        ddate,
        first_clus & 0xFFFF,
        size & 0xFFFFFFFF,
    )


def should_skip_file(name: str) -> bool:
    low = name.lower()
    return low in SKIP_FILENAMES or low.endswith(".img") or low.endswith(".img.tmp")


def scan_dir_tree(root_dir: str) -> tuple[int, int]:
    total_bytes = 0
    file_count = 0
    for dirpath, dirnames, filenames in os.walk(root_dir):
        dirnames[:] = sorted(d for d in dirnames if not should_skip_file(d))
        for fn in sorted(filenames):
            if should_skip_file(fn):
                continue
            fp = os.path.join(dirpath, fn)
            total_bytes += os.path.getsize(fp)
            file_count += 1
    return total_bytes, file_count


def compute_fat32_geom(size_mb: int) -> tuple[int, int, int, int]:
    """Return (total_sectors, part_sectors, sec_per_clus, fat_sectors)."""
    total_sectors = (size_mb * 1024 * 1024) // SECTOR_SIZE
    part_sectors = total_sectors - PART_START_LBA
    # Keep SecPerClus=1 up to 256 MiB so 64 MiB strictly has >= 65525 clusters (FAT32).
    if size_mb <= 256:
        sec_per_clus = 1
    elif size_mb <= 512:
        sec_per_clus = 2
    elif size_mb <= 1024:
        sec_per_clus = 4
    else:
        sec_per_clus = 8

    # Solve fat_sectors iteratively
    fat_sectors = 1
    for _ in range(16):
        data_sectors = part_sectors - RSVD_SECTORS - NUM_FATS * fat_sectors
        data_clusters = data_sectors // sec_per_clus
        needed = ((data_clusters + 2) * 4 + SECTOR_SIZE - 1) // SECTOR_SIZE
        if needed == fat_sectors:
            break
        fat_sectors = needed

    data_sectors = part_sectors - RSVD_SECTORS - NUM_FATS * fat_sectors
    data_clusters = data_sectors // sec_per_clus
    if data_clusters < 65525:
        raise ValueError(f"Image too small for FAT32 ({data_clusters} clusters < 65525)")
    if fat_sectors * (SECTOR_SIZE // 4) < data_clusters + 2:
        fat_sectors += 1
    return total_sectors, part_sectors, sec_per_clus, fat_sectors


def pack_image(src_dir: str, img_path: str, requested_size_mb: int) -> None:
    src_dir = os.path.abspath(src_dir)
    img_path = os.path.abspath(img_path)
    total_bytes, file_count = scan_dir_tree(src_dir)
    size_mb = max(requested_size_mb, (total_bytes // (1024 * 1024)) * 2 + 32)
    total_sectors, part_sectors, sec_per_clus, fat_sectors = compute_fat32_geom(size_mb)
    clus_bytes = sec_per_clus * SECTOR_SIZE
    data_start_lba = PART_START_LBA + RSVD_SECTORS + NUM_FATS * fat_sectors
    total_clusters = (part_sectors - RSVD_SECTORS - NUM_FATS * fat_sectors) // sec_per_clus

    # Build FAT array (index 0..total_clusters+1)
    fat = [0] * (total_clusters + 2)
    fat[0] = 0x0FFFFFF8
    fat[1] = 0x0FFFFFFF
    next_clus = 2

    def alloc_chain(n_clus: int) -> int:
        nonlocal next_clus
        if n_clus <= 0:
            return 0
        if next_clus + n_clus > total_clusters + 2:
            raise RuntimeError(f"Out of FAT32 image space (need {n_clus} clusters)")
        start = next_clus
        for i in range(n_clus - 1):
            fat[start + i] = start + i + 1
        fat[start + n_clus - 1] = FAT32_EOC
        next_clus += n_clus
        return start

    # Map cluster -> bytes to write
    cluster_writes: list[tuple[int, bytes]] = []

    def write_chain_data(first_clus: int, data: bytes) -> None:
        if first_clus == 0 or not data:
            return
        cluster_writes.append((first_clus, data))

    root_clus = alloc_chain(1)  # reserve cluster 2 for root (may extend if >16 entries)

    # First pass: collect tree nodes recursively and assign clusters
    def build_dir(host_path: str, my_clus: int, parent_clus: int, is_root: bool) -> None:
        nonlocal next_clus
        entries_raw = bytearray()
        if not is_root:
            entries_raw.extend(make_dirent(b".          ", 0x10, my_clus, 0))
            entries_raw.extend(make_dirent(b"..         ", 0x10, parent_clus if parent_clus != root_clus else 0, 0))

        used_sfn: set[bytes] = set()
        items = sorted(os.listdir(host_path))
        subdirs: list[tuple[str, int]] = []

        for name in items:
            if should_skip_file(name):
                continue
            full = os.path.join(host_path, name)
            sfn11, needs_lfn = make_short_name(name, used_sfn)
            if needs_lfn:
                entries_raw.extend(encode_lfn_entries(name, sfn11))
            ts = os.path.getmtime(full)
            if os.path.isdir(full):
                child_clus = alloc_chain(1)
                entries_raw.extend(make_dirent(sfn11, 0x10, child_clus, 0, ts))
                subdirs.append((full, child_clus))
            else:
                with open(full, "rb") as f:
                    data = f.read()
                fsize = len(data)
                if fsize == 0:
                    fclus = 0
                else:
                    nclus = (fsize + clus_bytes - 1) // clus_bytes
                    fclus = alloc_chain(nclus)
                    write_chain_data(fclus, data)
                entries_raw.extend(make_dirent(sfn11, 0x20, fclus, fsize, ts))

        # Ensure directory cluster chain fits entries_raw
        n_dir_clus = max(1, (len(entries_raw) + clus_bytes - 1) // clus_bytes)
        if n_dir_clus > 1:
            extra_start = alloc_chain(n_dir_clus - 1)
            fat[my_clus] = extra_start
        # If entries_raw spans >1 cluster and my_clus wasn't contiguous to extra_start, split per cluster!
        pad_len = n_dir_clus * clus_bytes - len(entries_raw)
        if pad_len > 0:
            entries_raw.extend(b"\x00" * pad_len)

        c = my_clus
        off = 0
        while c < 0x0FFFFFF8 and off < len(entries_raw):
            chunk = bytes(entries_raw[off : off + clus_bytes])
            cluster_writes.append((c, chunk))
            off += clus_bytes
            c = fat[c]

        for child_path, child_clus in subdirs:
            build_dir(child_path, child_clus, my_clus, False)

    build_dir(src_dir, root_clus, root_clus, True)

    # Assemble MBR
    mbr = bytearray(SECTOR_SIZE)
    part_entry = struct.pack(
        "<BBBBBBBBLL",
        0x80,            # active/bootable
        0xFE, 0xFF, 0xFF,
        0xEF,            # EFI System Partition
        0xFE, 0xFF, 0xFF,
        PART_START_LBA,
        part_sectors,
    )
    mbr[446 : 446 + 16] = part_entry
    mbr[510:512] = b"\x55\xAA"

    # Assemble FAT32 Boot Sector
    bpb = bytearray(SECTOR_SIZE)
    bpb[0:3] = b"\xEB\x58\x90"
    bpb[3:11] = b"MSDOS5.0"
    struct.pack_into("<HBHBHHBHHHLL", bpb, 11,
                     SECTOR_SIZE, sec_per_clus, RSVD_SECTORS, NUM_FATS,
                     0, 0, 0xF8, 0, 63, 255, PART_START_LBA, part_sectors)
    struct.pack_into("<LHHLLH", bpb, 36,
                     fat_sectors, 0, 0, root_clus, 1, 6)
    bpb[64] = 0x80       # DrvNum
    bpb[66] = 0x29       # BootSig
    struct.pack_into("<L", bpb, 67, 0x55454649)  # VolID
    bpb[71:82] = b"EFIAGENT   "
    bpb[82:90] = b"FAT32   "
    bpb[510:512] = b"\x55\xAA"

    # Assemble FSInfo
    free_count = (total_clusters + 2) - next_clus
    fsinfo = bytearray(SECTOR_SIZE)
    struct.pack_into("<L", fsinfo, 0, 0x41615252)
    struct.pack_into("<L", fsinfo, 484, 0x61417272)
    struct.pack_into("<LL", fsinfo, 488, free_count, next_clus if next_clus < total_clusters + 2 else 2)
    struct.pack_into("<L", fsinfo, 508, 0xAA550000)

    # Pack FAT table bytes
    fat_bytes = struct.pack(f"<{len(fat)}L", *fat)
    fat_pad = fat_sectors * SECTOR_SIZE - len(fat_bytes)
    if fat_pad > 0:
        fat_bytes += b"\x00" * fat_pad

    # Write sparse-friendly image atomically
    os.makedirs(os.path.dirname(img_path), exist_ok=True)
    tmp_path = img_path + ".tmp"
    with open(tmp_path, "wb") as f:
        f.truncate(total_sectors * SECTOR_SIZE)
        f.seek(0)
        f.write(mbr)
        f.seek(PART_START_LBA * SECTOR_SIZE)
        f.write(bpb)
        f.seek((PART_START_LBA + 1) * SECTOR_SIZE)
        f.write(fsinfo)
        f.seek((PART_START_LBA + 6) * SECTOR_SIZE)
        f.write(bpb)
        f.seek((PART_START_LBA + 7) * SECTOR_SIZE)
        f.write(fsinfo)
        fat1_off = (PART_START_LBA + RSVD_SECTORS) * SECTOR_SIZE
        f.seek(fat1_off)
        f.write(fat_bytes)
        f.seek(fat1_off + fat_sectors * SECTOR_SIZE)
        f.write(fat_bytes)
        for first_clus, data in cluster_writes:
            lba = data_start_lba + (first_clus - 2) * sec_per_clus
            f.seek(lba * SECTOR_SIZE)
            f.write(data)
    os.replace(tmp_path, img_path)
    print(f"Packed {file_count} files ({total_bytes} B) into FAT32 image {img_path} ({size_mb} MiB, {total_clusters} clusters)")


def sync_image(img_path: str, dst_dir: str) -> None:
    img_path = os.path.abspath(img_path)
    dst_dir = os.path.abspath(dst_dir)
    if not os.path.isfile(img_path):
        print(f"ESP image not found for sync: {img_path}", file=sys.stderr)
        sys.exit(2)

    with open(img_path, "rb") as f:
        mbr = f.read(SECTOR_SIZE)
        if len(mbr) < SECTOR_SIZE:
            raise RuntimeError("Truncated image")
        part_lba = 0
        if mbr[510:512] == b"\x55\xAA":
            ptype = mbr[446 + 4]
            pstart = struct.unpack_from("<L", mbr, 446 + 8)[0]
            if ptype != 0 and pstart > 0 and mbr[82:90] != b"FAT32   ":
                part_lba = pstart

        f.seek(part_lba * SECTOR_SIZE)
        bpb = f.read(SECTOR_SIZE)
        if bpb[510:512] != b"\x55\xAA":
            raise RuntimeError("Invalid FAT32 boot sector signature")

        bytes_per_sec, sec_per_clus, rsvd_sec, num_fats = struct.unpack_from("<HBHB", bpb, 11)
        fat_sz32 = struct.unpack_from("<L", bpb, 36)[0]
        root_clus = struct.unpack_from("<L", bpb, 44)[0]
        clus_bytes = bytes_per_sec * sec_per_clus
        fat_off = (part_lba + rsvd_sec) * bytes_per_sec
        data_lba = part_lba + rsvd_sec + num_fats * fat_sz32

        f.seek(fat_off)
        fat_raw = f.read(fat_sz32 * bytes_per_sec)
        fat = struct.unpack(f"<{len(fat_raw) // 4}L", fat_raw)

        def read_chain(start_clus: int, max_bytes: int | None = None) -> bytes:
            out = bytearray()
            c = start_clus & FAT32_MASK
            seen = set()
            while 2 <= c < len(fat) and c < 0x0FFFFFF8:
                if c in seen:
                    break
                seen.add(c)
                f.seek((data_lba + (c - 2) * sec_per_clus) * bytes_per_sec)
                chunk = f.read(clus_bytes)
                if max_bytes is not None and len(out) + len(chunk) > max_bytes:
                    out.extend(chunk[: max_bytes - len(out)])
                    break
                out.extend(chunk)
                c = fat[c] & FAT32_MASK
            return bytes(out)

        updated = 0
        visited_dirs = set()

        def walk_dir(start_clus: int, rel_prefix: str) -> None:
            nonlocal updated
            if start_clus in visited_dirs or start_clus < 2:
                return
            visited_dirs.add(start_clus)
            raw = read_chain(start_clus)
            lfn_parts: dict[int, tuple[int, str]] = {}

            for off in range(0, len(raw) - 31, 32):
                ent = raw[off : off + 32]
                first_b = ent[0]
                if first_b == 0x00:
                    break
                if first_b == 0xE5:
                    lfn_parts.clear()
                    continue
                attr = ent[11]
                if attr == 0x0F:
                    seq_raw = ent[0]
                    seq = seq_raw & 0x3F
                    chk = ent[13]
                    if (seq_raw & 0x40) != 0:
                        lfn_parts.clear()
                    u16_bytes = ent[1:11] + ent[14:26] + ent[28:32]
                    chars = []
                    for i in range(0, 26, 2):
                        cp = struct.unpack_from("<H", u16_bytes, i)[0]
                        if cp == 0x0000:
                            break
                        if cp != 0xFFFF:
                            chars.append(chr(cp))
                    lfn_parts[seq] = (chk, "".join(chars))
                    continue

                if (attr & 0x08) != 0:  # volume label
                    lfn_parts.clear()
                    continue

                sfn11 = ent[0:11]
                nt_res = ent[12]
                name = None
                if lfn_parts:
                    chk_expect = sfn_checksum(sfn11)
                    if all(v[0] == chk_expect for v in lfn_parts.values()):
                        parts = [lfn_parts[k][1] for k in sorted(lfn_parts.keys())]
                        name = "".join(parts)
                lfn_parts.clear()

                if not name:
                    stem = sfn11[0:8].decode("ascii", errors="replace").rstrip(" ")
                    ext = sfn11[8:11].decode("ascii", errors="replace").rstrip(" ")
                    if nt_res & 0x08:
                        stem = stem.lower()
                    if nt_res & 0x10:
                        ext = ext.lower()
                    name = f"{stem}.{ext}" if ext else stem

                if name in (".", ".."):
                    continue

                clus_hi = struct.unpack_from("<H", ent, 20)[0]
                clus_lo = struct.unpack_from("<H", ent, 26)[0]
                fsize = struct.unpack_from("<L", ent, 28)[0]
                fclus = (clus_hi << 16) | clus_lo
                rel_path = os.path.join(rel_prefix, name) if rel_prefix else name

                if (attr & 0x10) != 0:
                    os.makedirs(os.path.join(dst_dir, rel_path), exist_ok=True)
                    walk_dir(fclus, rel_path)
                else:
                    if should_skip_file(name):
                        continue
                    data = b"" if fsize == 0 else read_chain(fclus, fsize)
                    out_path = os.path.join(dst_dir, rel_path)
                    need_write = True
                    if os.path.isfile(out_path) and os.path.getsize(out_path) == len(data):
                        with open(out_path, "rb") as ef:
                            if ef.read() == data:
                                need_write = False
                    if need_write:
                        os.makedirs(os.path.dirname(out_path), exist_ok=True)
                        with open(out_path, "wb") as wf:
                            wf.write(data)
                        updated += 1

        walk_dir(root_clus, "")
    print(f"Synced {updated} updated/new file(s) from {img_path} to {dst_dir}")


def main() -> None:
    ap = argparse.ArgumentParser(description="FAT32 ESP image pack/sync helper")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack")
    p_pack.add_argument("src_dir")
    p_pack.add_argument("img_path")
    p_pack.add_argument("--size-mb", type=int, default=64)

    p_sync = sub.add_parser("sync")
    p_sync.add_argument("img_path")
    p_sync.add_argument("dst_dir")

    args = ap.parse_args()
    if args.cmd == "pack":
        pack_image(args.src_dir, args.img_path, args.size_mb)
    else:
        sync_image(args.img_path, args.dst_dir)


if __name__ == "__main__":
    main()
