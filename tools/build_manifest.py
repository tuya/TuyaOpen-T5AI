#!/usr/bin/env python3
# coding=utf-8
"""
Generate `<output_path>/artifacts/` and `<output_path>/artifacts/build-manifest.json`
(Schema v1) for T5AI (BK7258 dual-core CP + AP) builds.

Lives in the outer `platform/T5AI/tools/` adapter layer (called from
`platform/T5AI/build_example.py` after `make` finishes) so the upstream
`t5_os/` tree remains completely untouched. Uses Python standard library only.
"""

from __future__ import annotations

import csv
import hashlib
import json
import os
import re
import shutil
import subprocess
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple


ARTIFACTS_DIR_NAME = "artifacts"
MANIFEST_FILENAME = "build-manifest.json"
SCHEMA_VERSION = 1
DEFAULT_TOP_MODULES = 20

_MEM_LINE_RE = re.compile(
    r"^\s*([A-Za-z0-9_]+):\s+(\d+(?:\.\d+)?)\s*([KMGT]?B)\s+(\d+(?:\.\d+)?)\s*([KMGT]?B)\s+([\d.]+)%"
)
_MAP_CFG_ROW_RE = re.compile(
    r"^\s*([A-Za-z0-9_]+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+([a-zA-Z]+)"
)


def _unit_to_bytes(value: float, unit: str) -> int:
    u = unit.strip().upper()
    if u == "B":
        return int(round(value))
    if u in ("K", "KB"):
        return int(round(value * 1024))
    if u in ("M", "MB"):
        return int(round(value * 1024 * 1024))
    if u in ("G", "GB"):
        return int(round(value * 1024 * 1024 * 1024))
    return int(round(value))


def _parse_size_str(size_str: str) -> int:
    s = size_str.strip()
    if not s:
        return 0
    if s.lower().startswith("0x"):
        return int(s, 16)
    m = re.match(r"^(\d+(?:\.\d+)?)\s*([KMG]?B?)$", s, re.IGNORECASE)
    if not m:
        return int(s)
    val = float(m.group(1))
    unit = m.group(2) or "B"
    return _unit_to_bytes(val, unit)


def _parse_offset_str(offset_str: str) -> Optional[int]:
    s = offset_str.strip()
    if not s:
        return None
    if s.lower().startswith("0x"):
        return int(s, 16)
    return int(s)


def _sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def _git_short_head(repo_dir: str) -> Optional[str]:
    if not repo_dir or not os.path.isdir(repo_dir):
        return None
    try:
        res = subprocess.run(
            ["git", "-C", repo_dir, "rev-parse", "--short", "HEAD"],
            capture_output=True,
            text=True,
            timeout=3,
            check=True,
        )
        sha = res.stdout.strip()
        return sha or None
    except Exception:
        return None


def _classify_partition(name: str, raw_type: str) -> Tuple[str, Optional[str]]:
    low = name.lower()
    if "boot" in low:
        return "boot", None
    if "cp_app" in low or low == "cp":
        return "app", "cp"
    if "ap_app" in low or low == "ap":
        return "app", "ap"
    if low == "ota":
        return "ota", None
    if "ota_mgr" in low or "usr_config" in low:
        return "data", None
    if "tuya_data" in low or "nvs" in low or "kv" in low or "easyflash" in low:
        return "nvs", None
    if "rf" in low or "net" in low:
        return "rf", None
    if raw_type.lower() == "code":
        return "app", None
    if raw_type.lower() == "data":
        return "data", None
    return "other", None


def parse_auto_partitions_csv(csv_path: str) -> Tuple[int, List[Dict[str, Any]]]:
    """Parse Armino `auto_partitions.csv` into Schema v1 partitions.

    In T5AI/T9 `auto_partitions.csv`, `Size` is already the physical flash
    partition size (68K-aligned for `code` partitions). Because Beken CRC-16
    uses 34 physical bytes per 32 payload bytes, `usableBytes` for `code`
    partitions is `(sizeBytes * 32) // 34`.
    """
    partitions: List[Dict[str, Any]] = []
    if not os.path.isfile(csv_path):
        return 0, partitions

    current_offset = 0
    with open(csv_path, "r", encoding="utf-8") as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            if line.lower().startswith("name,"):
                continue
            cols = [c.strip() for c in line.split(",")]
            if len(cols) < 4:
                continue
            name, offset_str, size_str, raw_type = cols[0], cols[1], cols[2], cols[3]
            size_bytes = _parse_size_str(size_str)
            if not name or size_bytes <= 0:
                continue
            explicit_offset = _parse_offset_str(offset_str)
            offset = explicit_offset if explicit_offset is not None else current_offset
            current_offset = offset + size_bytes

            part_type, core = _classify_partition(name, raw_type)
            entry: Dict[str, Any] = {
                "name": name,
                "offset": offset,
                "sizeBytes": size_bytes,
                "type": part_type,
            }
            if raw_type.lower() == "code":
                entry["usableBytes"] = (size_bytes * 32) // 34
            if core is not None:
                entry["core"] = core
            partitions.append(entry)

    partitions.sort(key=lambda p: p["offset"])
    total_bytes = max((p["offset"] + p["sizeBytes"] for p in partitions), default=0)
    return total_bytes, partitions


def parse_app_memory_txt(mem_path: str) -> Dict[str, Dict[str, int]]:
    """Parse GNU ld `--print-memory-usage` output (`app_memory.txt`)."""
    regions: Dict[str, Dict[str, int]] = {}
    if not os.path.isfile(mem_path):
        return regions
    with open(mem_path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = _MEM_LINE_RE.match(line)
            if not m:
                continue
            name = m.group(1)
            used_bytes = _unit_to_bytes(float(m.group(2)), m.group(3))
            total_bytes = _unit_to_bytes(float(m.group(4)), m.group(5))
            regions[name] = {"usedBytes": used_bytes, "totalBytes": total_bytes}
    return regions


def parse_map_origins(map_path: str) -> Dict[str, int]:
    """Stream GNU ld `.map` until `Memory Configuration` ends and return `{name: origin}`."""
    origins: Dict[str, int] = {}
    if not os.path.isfile(map_path):
        return origins
    in_mem_cfg = False
    with open(map_path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if not in_mem_cfg:
                if line.strip() == "Memory Configuration":
                    in_mem_cfg = True
                continue
            stripped = line.strip()
            if stripped.startswith("*default*"):
                break
            m = _MAP_CFG_ROW_RE.match(line)
            if m:
                origins[m.group(1)] = int(m.group(2), 16)
    return origins


def parse_ram_regions_csv(csv_path: str) -> Dict[str, int]:
    """Extract total physical SRAM and PSRAM capacities from `ram_regions.csv`."""
    totals = {"sram": 0, "psram": 0}
    if not os.path.isfile(csv_path):
        return totals
    psram_declared = 0
    sram_sum = 0
    psram_sum = 0
    with open(csv_path, "r", encoding="utf-8") as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            if "=" in line and "," not in line:
                key, val = line.split("=", 1)
                if "PSRAM" in key.upper() and "SIZE" in key.upper():
                    psram_declared = _parse_size_str(val)
                continue
            cols = [c.strip() for c in line.split(",")]
            if len(cols) < 4:
                continue
            kind = cols[1].upper()
            size_bytes = _parse_size_str(cols[3])
            if kind == "SRAM":
                sram_sum += size_bytes
            elif kind == "PSRAM":
                psram_sum += size_bytes
    totals["sram"] = sram_sum
    totals["psram"] = psram_declared or psram_sum
    return totals


def _classify_memory_kind(region_name: str) -> str:
    up = region_name.upper()
    if "PSRAM" in up:
        return "psram"
    if "TCM" in up:
        return "tcm"
    if "IRAM" in up:
        return "iram"
    if "DRAM" in up:
        return "dram"
    if "RAM" in up or "SPINLOCK" in up or "SWAP" in up:
        return "sram"
    return "other"


def _build_memory_section(
    cp_mem: Dict[str, Dict[str, int]],
    ap_mem: Dict[str, Dict[str, int]],
    cp_origins: Dict[str, int],
    ap_origins: Dict[str, int],
    ram_totals: Dict[str, int],
) -> Optional[Dict[str, Any]]:
    if not cp_mem and not ap_mem:
        return None

    regions: List[Dict[str, Any]] = []
    swap_emitted = False
    swap_used = 0
    swap_total = 0

    def _emit_core(core: str, mem: Dict[str, Dict[str, int]], origins: Dict[str, int]) -> None:
        nonlocal swap_emitted, swap_used, swap_total
        prefix = core.upper()
        for rname, stats in mem.items():
            if rname.upper() == "FLASH":
                continue
            if rname.upper() == "SWAP":
                swap_used = max(swap_used, stats["usedBytes"])
                swap_total = max(swap_total, stats["totalBytes"])
                if not swap_emitted:
                    entry: Dict[str, Any] = {
                        "name": "SWAP",
                        "kind": "sram",
                        "usedBytes": stats["usedBytes"],
                        "totalBytes": stats["totalBytes"],
                    }
                    if rname in origins:
                        entry["origin"] = origins[rname]
                    regions.append(entry)
                    swap_emitted = True
                continue
            entry = {
                "name": f"{prefix} {rname}",
                "kind": _classify_memory_kind(rname),
                "core": core,
                "usedBytes": stats["usedBytes"],
                "totalBytes": stats["totalBytes"],
            }
            if rname in origins:
                entry["origin"] = origins[rname]
            regions.append(entry)

    _emit_core("cp", cp_mem, cp_origins)
    _emit_core("ap", ap_mem, ap_origins)

    # Physical SRAM summary on BK7258:
    # `.ramcode` inside RAM (0x280xxxxx) already reserves SIZEOF(.iram) (aliased
    # at 0x080xxxxx), so summing CP RAM + AP RAM + AP SPINLOCK + SWAP (once)
    # gives exact static SRAM usage without double-counting IRAM or SWAP.
    sram_used = (
        cp_mem.get("RAM", {}).get("usedBytes", 0)
        + ap_mem.get("RAM", {}).get("usedBytes", 0)
        + ap_mem.get("SPINLOCK", {}).get("usedBytes", 0)
        + swap_used
    )
    sram_total = ram_totals.get("sram", 0) or (
        cp_mem.get("RAM", {}).get("totalBytes", 0)
        + ap_mem.get("RAM", {}).get("totalBytes", 0)
        + ap_mem.get("SPINLOCK", {}).get("totalBytes", 0)
        + swap_total
    )

    psram_used = 0
    psram_fallback_total = 0
    for mem in (cp_mem, ap_mem):
        for rname, stats in mem.items():
            if "PSRAM" in rname.upper():
                psram_used += stats["usedBytes"]
                psram_fallback_total += stats["totalBytes"]
    psram_total = ram_totals.get("psram", 0) or psram_fallback_total

    summary: Dict[str, Dict[str, int]] = {}
    if sram_total > 0:
        summary["sram"] = {"usedBytes": sram_used, "totalBytes": sram_total}
    if psram_total > 0:
        summary["psram"] = {"usedBytes": psram_used, "totalBytes": psram_total}

    result: Dict[str, Any] = {
        "source": "linker_memory_usage",
        "regions": regions,
    }
    if summary:
        result["summary"] = summary
    return result


def parse_size_map_csvs(
    cp_csv: Optional[str],
    ap_csv: Optional[str],
    top_n: int = DEFAULT_TOP_MODULES,
) -> Optional[Dict[str, Any]]:
    """Parse CP/AP `size_map_total.csv` into top-N module items."""
    items: List[Dict[str, Any]] = []

    def _read_one(csv_path: Optional[str], core: str) -> None:
        if not csv_path or not os.path.isfile(csv_path):
            return
        with open(csv_path, "r", encoding="utf-8", errors="replace", newline="") as f:
            reader = csv.DictReader(f)
            for row in reader:
                raw_name = (row.get("filename") or "").strip()
                if not raw_name:
                    continue
                mod_name = os.path.basename(raw_name.replace("\\", "/")) or raw_name
                try:
                    flash_b = int(row.get("flash") or 0)
                    ram_b = int(row.get("ram") or 0)
                    text_b = int(row.get("text") or 0)
                    rodata_b = int(row.get("rodata") or 0)
                    data_b = int(row.get("data") or 0)
                    bss_b = int(row.get("bss") or 0)
                except ValueError:
                    continue
                if flash_b <= 0 and ram_b <= 0:
                    continue
                items.append({
                    "name": mod_name,
                    "core": core,
                    "flashBytes": flash_b,
                    "ramBytes": ram_b,
                    "textBytes": text_b,
                    "rodataBytes": rodata_b,
                    "dataBytes": data_b,
                    "bssBytes": bss_b,
                })

    _read_one(cp_csv, "cp")
    _read_one(ap_csv, "ap")
    if not items:
        return None
    items.sort(key=lambda x: (x["flashBytes"], x["ramBytes"]), reverse=True)
    return {
        "source": "size_map_total.csv",
        "items": items[:top_n],
    }


def _atomic_write_json(dst_path: str, payload: Dict[str, Any]) -> None:
    tmp_path = dst_path + ".tmp"
    with open(tmp_path, "w", encoding="utf-8") as f:
        json.dump(payload, f, indent=2, ensure_ascii=False)
        f.write("\n")
    os.replace(tmp_path, dst_path)


def _stage_symbol_file(debug_copy: str, build_src: str, dst_path: str) -> bool:
    """Place a symbol file into `artifacts/` without duplicating it in `debug/`.

    If upstream `tuya_package.py` already copied `app.elf`/`app.map` into
    `<output>/debug/<core>/`, move it into `<output>/artifacts/` (zero extra
    disk copy). Otherwise copy directly from `t5_os/build/...`.
    """
    if os.path.isfile(debug_copy):
        shutil.move(debug_copy, dst_path)
        return True
    if os.path.isfile(build_src):
        shutil.copy2(build_src, dst_path)
        return True
    return False


def generate_t5_build_manifest(
    *,
    output_path: str,
    app_name: str,
    version: str,
    chip: str,
    partition_csv: str,
    ram_regions_csv: str,
    cp_build_dir: str,
    ap_build_dir: str,
    platform_name: str = "T5AI",
    product_line: Optional[str] = "tuyaopen",
    board: Optional[str] = None,
    framework: Optional[str] = None,
    sdk_root: Optional[str] = None,
    platform_root: Optional[str] = None,
) -> str:
    """Populate `<output_path>/artifacts/` with symbols and `build-manifest.json`.

    Returns the path to the written `build-manifest.json`.
    """
    artifacts_dir = os.path.join(output_path, ARTIFACTS_DIR_NAME)
    if os.path.isdir(artifacts_dir):
        shutil.rmtree(artifacts_dir, ignore_errors=True)
    Path(artifacts_dir).mkdir(parents=True, exist_ok=True)

    warnings: List[str] = []

    # 1. Stage CP & AP .elf / .map into `<output_path>/artifacts/`
    #    Move from `<output_path>/debug/<chip>{,_ap}/` when present so we don't
    #    store duplicate ~48 MB copies across `debug/` and `artifacts/`.
    debug_cp_dir = os.path.join(output_path, "debug", chip)
    debug_ap_dir = os.path.join(output_path, "debug", f"{chip}_ap")
    symbols: List[Dict[str, Any]] = []
    staged_maps: Dict[str, str] = {}

    for core, build_dir, debug_dir in (
        ("cp", cp_build_dir, debug_cp_dir),
        ("ap", ap_build_dir, debug_ap_dir),
    ):
        sym_entry: Dict[str, Any] = {
            "core": core,
            "arch": "arm-cortex-m33",
            "toolchainPrefix": "arm-none-eabi-",
        }
        dst_elf_name = f"{app_name}_{core}_{version}.elf"
        dst_elf_path = os.path.join(artifacts_dir, dst_elf_name)
        if _stage_symbol_file(
            os.path.join(debug_dir, "app.elf"),
            os.path.join(build_dir, "app.elf"),
            dst_elf_path,
        ):
            sym_entry["elf"] = f"{ARTIFACTS_DIR_NAME}/{dst_elf_name}"

        dst_map_name = f"{app_name}_{core}_{version}.map"
        dst_map_path = os.path.join(artifacts_dir, dst_map_name)
        if _stage_symbol_file(
            os.path.join(debug_dir, "app.map"),
            os.path.join(build_dir, "app.map"),
            dst_map_path,
        ):
            sym_entry["map"] = f"{ARTIFACTS_DIR_NAME}/{dst_map_name}"
            staged_maps[core] = dst_map_path

        if "elf" in sym_entry or "map" in sym_entry:
            symbols.append(sym_entry)

    # 2. Parse linker memory usage & origins
    cp_mem = parse_app_memory_txt(os.path.join(cp_build_dir, "app_memory.txt"))
    ap_mem = parse_app_memory_txt(os.path.join(ap_build_dir, "app_memory.txt"))
    cp_origins = parse_map_origins(staged_maps.get("cp") or os.path.join(cp_build_dir, "app.map"))
    ap_origins = parse_map_origins(staged_maps.get("ap") or os.path.join(ap_build_dir, "app.map"))
    ram_totals = parse_ram_regions_csv(ram_regions_csv)

    # 3. Parse flash partition table and attach real CP/AP flash usage
    flash_total, partitions = parse_auto_partitions_csv(partition_csv)
    cp_flash_used = cp_mem.get("FLASH", {}).get("usedBytes")
    if cp_flash_used is None:
        cp_bin = os.path.join(cp_build_dir, "app.bin")
        if os.path.isfile(cp_bin):
            cp_flash_used = os.path.getsize(cp_bin)
    ap_flash_used = ap_mem.get("FLASH", {}).get("usedBytes")
    if ap_flash_used is None:
        ap_bin = os.path.join(ap_build_dir, "app.bin")
        if os.path.isfile(ap_bin):
            ap_flash_used = os.path.getsize(ap_bin)

    ota_capacity: Optional[int] = None
    ua_capacity = 0
    for part in partitions:
        if part.get("core") == "cp" and cp_flash_used is not None:
            part["usedBytes"] = cp_flash_used
        elif part.get("core") == "ap" and ap_flash_used is not None:
            part["usedBytes"] = ap_flash_used
        if part.get("type") == "ota":
            ota_capacity = part["sizeBytes"]
        if part["name"] in ("primary_tuyaboot", "primary_cp_app", "primary_ap_app"):
            ua_capacity += part.get("usableBytes", part["sizeBytes"])

    flash_section: Optional[Dict[str, Any]] = None
    if flash_total > 0 and partitions:
        src = "auto_partitions.csv+app_memory.txt" if (cp_mem or ap_mem) else "auto_partitions.csv"
        flash_section = {
            "totalBytes": flash_total,
            "source": src,
            "partitions": partitions,
        }
    else:
        warnings.append(f"partition table unavailable: {partition_csv}")

    # 4. Collect top-level firmware binaries (QIO / UA / UG) + flashPlan
    artifacts: List[Dict[str, Any]] = []
    qio_segment: Optional[Dict[str, Any]] = None
    role_specs = (
        ("QIO", f"{app_name}_QIO_{version}.bin", None, flash_total if flash_total > 0 else None),
        ("UA",  f"{app_name}_UA_{version}.bin",  None, ua_capacity if ua_capacity > 0 else None),
        ("UG",  f"{app_name}_UG_{version}.bin",  "ota" if ota_capacity else None, ota_capacity),
    )
    for role, filename, target_part, cap_bytes in role_specs:
        fpath = os.path.join(output_path, filename)
        if not os.path.isfile(fpath):
            continue
        size_b = os.path.getsize(fpath)
        digest = _sha256_file(fpath)
        item: Dict[str, Any] = {
            "role": role,
            "path": filename,
            "sizeBytes": size_b,
            "sha256": digest,
        }
        if target_part:
            item["targetPartition"] = target_part
        if cap_bytes:
            item["capacityBytes"] = cap_bytes
        artifacts.append(item)
        if role == "QIO":
            qio_segment = {
                "name": "all",
                "path": filename,
                "offset": 0,
                "sizeBytes": size_b,
                "sha256": digest,
            }

    # 5. Memory & module breakdown
    memory_section = _build_memory_section(cp_mem, ap_mem, cp_origins, ap_origins, ram_totals)
    modules_section = parse_size_map_csvs(
        os.path.join(cp_build_dir, "size_map_total.csv"),
        os.path.join(ap_build_dir, "size_map_total.csv"),
    )

    # 6. Assemble manifest v1
    project: Dict[str, Any] = {
        "name": app_name,
        "version": version,
        "platform": platform_name,
        "chip": chip,
        "targetType": "mcu",
        "arch": "arm-cortex-m33",
    }
    if product_line:
        project["productLine"] = product_line
    if board:
        project["board"] = board
    if framework:
        project["framework"] = framework
    sdk_commit = _git_short_head(sdk_root or "")
    if sdk_commit:
        project["sdkCommit"] = sdk_commit
    platform_commit = _git_short_head(platform_root or "")
    if platform_commit:
        project["platformCommit"] = platform_commit

    manifest: Dict[str, Any] = {
        "schemaVersion": SCHEMA_VERSION,
        "generatedAt": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "project": project,
        "artifacts": artifacts,
    }
    if symbols:
        manifest["symbols"] = symbols
    if qio_segment is not None:
        manifest["flashPlan"] = {
            "device": platform_name,
            "defaultMode": "qio",
            "defaultBaudrate": 2000000,
            "modes": {
                "qio": [qio_segment],
            },
        }
    if flash_section is not None:
        manifest["flash"] = flash_section
    if memory_section is not None:
        manifest["memory"] = memory_section
    if modules_section is not None:
        manifest["modules"] = modules_section
    if warnings:
        manifest["warnings"] = warnings

    manifest_path = os.path.join(artifacts_dir, MANIFEST_FILENAME)
    _atomic_write_json(manifest_path, manifest)
    return manifest_path
