"""
Скрипт для запуска сценариев с указанными флагами или TOML-конфигом.

Дворников Андрей, 2026
"""

import argparse
import os
import subprocess
import tempfile
try:
    import tomllib
except ModuleNotFoundError:
    import tomli as tomllib
from pathlib import Path

NS3_DIR = Path(__file__).resolve().parent.parent


def resolve_traffic(cfg: dict) -> list[tuple[int, int, float, float]]:
    entries = []
    for group in cfg.get("traffic", []):
        count = int(group.get("count", 1))
        packet_size = int(group["packet_size"])
        total_bytes = int(group.get("total_bytes", 0))
        interval_ms = float(group.get("interval_ms", 10.0))
        start_s = float(group.get("start_s", 0.2))
        for _ in range(count):
            entries.append((packet_size, total_bytes, interval_ms, start_s))
    return entries


def resolve_positions(topology: dict) -> list[tuple[float, float]]:
    positions = []
    for item in topology.get("positions", []):
        if len(item) != 2:
            raise ValueError(f"Ожидалась пара [x, y], получено: {item}")
        positions.append((float(item[0]), float(item[1])))
    return positions


def main():
    parser = argparse.ArgumentParser(description="Запуск сценария ns-3")
    parser.add_argument("--config", default=None, help="Путь к TOML-конфигу сценария")
    parser.add_argument("--scenario", default=None)
    parser.add_argument("--scheduler", default=None, choices=["rr", "pf", "srpt"])
    parser.add_argument("--ues", type=int, default=None)
    parser.add_argument("--sim-time", type=float, default=None)
    parser.add_argument("--seed", type=int, default=None, help="Номер прогона RngRun")
    parser.add_argument(
        "--format",
        dest="out_format",
        default=None,
        choices=["json", "txt"],
        help="Формат вывода метрик (по SPEC_GUI.md)",
    )
    parser.add_argument(
        "--output",
        default=None,
        help="Имя выходного файла в scratch/ (с расширением или без)",
    )
    parser.add_argument("--cell-radius", type=float, default=None, help="Радиус соты (м)")
    parser.add_argument("--tx-power", type=float, default=None, help="Мощность eNodeB (dBm)")
    parser.add_argument(
        "--bw-rb",
        type=int,
        default=None,
        choices=[6, 15, 25, 50, 75, 100],
        help="Ширина полосы в RB",
    )
    parser.add_argument(
        "--pathloss",
        default=None,
        choices=["friis", "logdistance", "okumura"],
        help="Модель затухания сигнала",
    )
    parser.add_argument("--ue-speed", type=float, default=None, help="Скорость абонентов (м/с)")
    parser.add_argument("--rlc-buffer-bytes", type=int, default=None, help="Размер буфера RLC UM (байт)")
    parser.add_argument("--p2p-data-rate", default=None, help="Скорость канала PGW-RemoteHost")
    parser.add_argument("--p2p-delay-ms", type=float, default=None, help="Задержка канала PGW-RemoteHost (мс)")
    parser.add_argument("--mac-traces", action="store_true", help="Включить выгрузку DlMacStats.txt")
    parser.add_argument("--flows-output", default=None, help="CSV со временем завершения потоков")
    args = parser.parse_args()

    cfg = {}
    if args.config:
        with open(args.config, "rb") as f:
            cfg = tomllib.load(f)

    scenario = args.scenario or cfg.get("scenario", "scratch/scenario-compare")
    scheduler = args.scheduler or cfg.get("scheduler", "rr")
    if scheduler not in {"rr", "pf", "srpt"}:
        parser.error(f"Недопустимый планировщик в конфиге: {scheduler}")

    sim_time = args.sim_time if args.sim_time is not None else float(cfg.get("sim_time", 5.0))
    seed = args.seed if args.seed is not None else int(cfg.get("seed", 1))
    out_format = args.out_format or cfg.get("format", "json")
    if out_format not in {"json", "txt"}:
        parser.error(f"Недопустимый формат в конфиге: {out_format}")

    topology = cfg.get("topology", {})
    radio = cfg.get("radio", {})

    cell_radius = (
        args.cell_radius
        if args.cell_radius is not None
        else float(topology.get("cell_radius", radio.get("cell_radius", 100.0)))
    )
    ue_speed = (
        args.ue_speed
        if args.ue_speed is not None
        else float(topology.get("ue_speed", radio.get("ue_speed", 0.0)))
    )
    positions = resolve_positions(topology)

    tx_power = (
        args.tx_power if args.tx_power is not None else float(radio.get("tx_power_dbm", 43.0))
    )
    bw_rb = args.bw_rb if args.bw_rb is not None else int(radio.get("bw_rb", 25))
    if bw_rb not in {6, 15, 25, 50, 75, 100}:
        parser.error(f"Недопустимая ширина полосы bw_rb: {bw_rb}")
    pathloss = args.pathloss or radio.get("pathloss", "logdistance")
    if pathloss not in {"friis", "logdistance", "okumura"}:
        parser.error(f"Недопустимая модель затухания pathloss: {pathloss}")

    rlc_buffer_bytes = (
        args.rlc_buffer_bytes
        if args.rlc_buffer_bytes is not None
        else int(radio.get("rlc_buffer_bytes", cfg.get("rlc_buffer_bytes", 0)))
    )
    p2p_cfg = cfg.get("p2p", {})
    p2p_data_rate = args.p2p_data_rate or p2p_cfg.get("data_rate", "10Gb/s")
    p2p_delay_ms = (
        args.p2p_delay_ms
        if args.p2p_delay_ms is not None
        else float(p2p_cfg.get("delay_ms", 10.0))
    )
    mac_traces = args.mac_traces or bool(cfg.get("mac_traces", False))
    flows_output = args.flows_output or cfg.get("flows_output")

    traffic_entries = resolve_traffic(cfg)
    if traffic_entries:
        ues = len(traffic_entries)
    elif positions:
        ues = len(positions)
    else:
        ues = args.ues if args.ues is not None else int(cfg.get("ues", 3))

    output_arg = args.output or cfg.get("output")
    if output_arg:
        out_path = Path(output_arg)
        if out_path.suffix in {".json", ".txt"} and out_path.suffix != f".{out_format}":
            parser.error(
                f"Расширение файла '{out_path.suffix}' не совпадает с --format {out_format}"
            )
        out_name = output_arg if out_path.suffix else f"{output_arg}.{out_format}"
    else:
        out_name = f"{scheduler}_ues{ues}_seed{seed}.{out_format}"

    tmp_files = []
    try:
        cmd_parts = [
            scenario,
            f"--scheduler={scheduler}",
            f"--numUes={ues}",
            f"--simTime={sim_time}",
            f"--RngRun={seed}",
            f"--outputFile={out_name}",
            f"--outputFormat={out_format}",
            f"--cellRadius={cell_radius}",
            f"--txPowerDbm={tx_power}",
            f"--dlBandwidth={bw_rb}",
            f"--pathloss={pathloss}",
            f"--ueSpeed={ue_speed}",
            f"--rlcBufferBytes={rlc_buffer_bytes}",
            f"--p2pDataRate={p2p_data_rate}",
            f"--p2pDelayMs={p2p_delay_ms}",
            f"--macTraces={1 if mac_traces else 0}",
        ]
        if flows_output:
            cmd_parts.append(f"--flowsOutput={flows_output}")

        if traffic_entries:
            with tempfile.NamedTemporaryFile(
                mode="w", suffix=".txt", delete=False, encoding="utf-8"
            ) as tmp:
                for pkt_sz, total_b, interval_ms, start_s in traffic_entries:
                    tmp.write(f"{pkt_sz} {total_b} {interval_ms} {start_s}\n")
                tmp_files.append(tmp.name)
            cmd_parts.append(f"--trafficFile={tmp.name}")

        if positions:
            with tempfile.NamedTemporaryFile(
                mode="w", suffix=".txt", delete=False, encoding="utf-8"
            ) as tmp:
                for x, y in positions:
                    tmp.write(f"{x} {y}\n")
                tmp_files.append(tmp.name)
            cmd_parts.append(f"--positionsFile={tmp.name}")

        cmd_str = " ".join(cmd_parts)
        print(f'Running: ./ns3 run "{cmd_str}"')
        subprocess.run(["./ns3", "run", cmd_str], cwd=NS3_DIR, check=True)
    finally:
        for path in tmp_files:
            if os.path.exists(path):
                os.remove(path)


if __name__ == "__main__":
    main()
