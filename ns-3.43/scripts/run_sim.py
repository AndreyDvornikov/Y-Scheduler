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
    args = parser.parse_args()

    cmd_str = (
        f"{args.scenario} "
        f"--scheduler={args.scheduler} "
        f"--numUes={args.ues} "
        f"--simTime={args.sim_time}"
    )

    print(f'Running: ./ns3 run "{cmd_str}"')
    subprocess.run(["./ns3", "run", cmd_str], cwd=NS3_DIR, check=True)


if __name__ == "__main__":
    main()
