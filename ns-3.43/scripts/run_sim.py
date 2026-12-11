"""
Скрипт для запуска сценариев с указанными флагами.

Дворников Андрей, 2026
"""

import argparse
import subprocess
from pathlib import Path

NS3_DIR = Path(__file__).resolve().parent.parent


def main():
    parser = argparse.ArgumentParser(description="Запуск сценария ns-3")
    parser.add_argument("--scenario", default="scratch/scenario-compare")
    parser.add_argument("--scheduler", default="rr", choices=["rr", "pf", "srpt"])
    parser.add_argument("--ues", type=int, default=3)
    parser.add_argument("--sim-time", type=float, default=5.0)
    parser.add_argument("--seed", type=int, default=1, help="Номер прогона RngRun")
    parser.add_argument(
        "--format",
        dest="out_format",
        default="json",
        choices=["json", "txt"],
        help="Формат вывода метрик (по SPEC_GUI.md)",
    )
    parser.add_argument(
        "--output",
        default=None,
        help="Имя выходного файла в scratch/ (с расширением или без)",
    )
    args = parser.parse_args()

    if args.output:
        out_path = Path(args.output)
        if out_path.suffix in {".json", ".txt"} and out_path.suffix != f".{args.out_format}":
            parser.error(
                f"Расширение файла '{out_path.suffix}' не совпадает с --format {args.out_format}"
            )
        out_name = args.output if out_path.suffix else f"{args.output}.{args.out_format}"
    else:
        out_name = f"{args.scheduler}_ues{args.ues}_seed{args.seed}.{args.out_format}"

    cmd_str = (
        f"{args.scenario} "
        f"--scheduler={args.scheduler} "
        f"--numUes={args.ues} "
        f"--simTime={args.sim_time} "
        f"--RngRun={args.seed} "
        f"--outputFile={out_name} "
        f"--outputFormat={args.out_format}"
    )

    print(f'Running: ./ns3 run "{cmd_str}"')
    subprocess.run(["./ns3", "run", cmd_str], cwd=NS3_DIR, check=True)


if __name__ == "__main__":
    main()
