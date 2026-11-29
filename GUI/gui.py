import json
import os
import tkinter as tk
from tkinter import messagebox
import matplotlib.pyplot as plt


# Путь к папке scratch в ns-3.
SCRATCH_DIR = os.path.join(os.path.dirname(__file__), "..", "ns-3.43", "scratch")


def load_json_metric(filepath, metric_name):
    """Читает метрику из JSON-файла и возвращает данные по абонентам, единицы и заголовок."""
    with open(filepath, "r", encoding="utf-8") as file:
        data = json.load(file)

    if not isinstance(data, dict) or "metrics" not in data:
        raise ValueError("В JSON-файле отсутствует раздел 'metrics'.")

    metrics = data["metrics"]
    if metric_name not in metrics:
        raise ValueError(f"Метрика '{metric_name}' не найдена в файле.")

    metric_block = metrics[metric_name]
    times = metric_block.get("time")
    series = metric_block.get("series")
    unit = metric_block.get("unit", "Mbps")

    if not isinstance(times, list) or not isinstance(series, dict) or len(times) == 0:
        raise ValueError("Некорректные поля 'time' или 'series' в JSON-файле.")

    times_float = [float(t) for t in times]
    result = {}
    for ue_name, values in series.items():
        if not isinstance(values, list) or len(values) != len(times_float):
            raise ValueError(f"Длина ряда для '{ue_name}' не совпадает с длиной 'time'.")
        result[ue_name] = {
            "time": times_float,
            "values": [float(v) for v in values],
        }

    metadata = data.get("metadata", {})
    scheduler = metadata.get("scheduler", "")
    return result, unit, scheduler


def load_txt_metric(filepath, metric_name):
    """Читает метрику из TXT-таблицы и возвращает данные по абонентам, единицы и заголовок."""
    scheduler = ""
    lines = []

    with open(filepath, "r", encoding="utf-8") as file:
        for raw_line in file:
            line = raw_line.strip()
            if not line:
                continue
            if line.startswith("#"):
                if "scheduler:" in line.lower():
                    scheduler = line.split(":", 1)[1].strip()
                continue
            lines.append(line)

    if len(lines) < 2:
        raise ValueError("В TXT-файле недостаточно строк (нужен заголовок и хотя бы одна строка данных).")

    header = lines[0].split()
    if "time" not in header or "ue" not in header or metric_name not in header:
        raise ValueError(f"В заголовке TXT-файла должны быть столбцы: time, ue, {metric_name}.")

    time_idx = header.index("time")
    ue_idx = header.index("ue")
    metric_idx = header.index(metric_name)

    result = {}
    for row_num, line in enumerate(lines[1:], start=2):
        parts = line.split()
        if len(parts) <= max(time_idx, ue_idx, metric_idx):
            raise ValueError(f"Недостаточно столбцов в строке {row_num}.")

        t = float(parts[time_idx])
        ue_name = parts[ue_idx]
        value = float(parts[metric_idx])

        if ue_name not in result:
            result[ue_name] = {"time": [], "values": []}
        result[ue_name]["time"].append(t)
        result[ue_name]["values"].append(value)

    if not result:
        raise ValueError("В TXT-файле нет данных для построения графика.")

    return result, "Mbps", scheduler


def resolve_filepath(raw_name, selected_format):
    """Проверяет имя файла, подставляет расширение при необходимости и возвращает полный путь."""
    filename = raw_name.strip()
    if not filename:
        raise ValueError("Введите имя файла.")

    _, ext = os.path.splitext(filename)
    if ext == "":
        filename = filename + selected_format
    elif ext.lower() != selected_format:
        raise ValueError(
            f"Выбран формат '{selected_format}', но указано расширение '{ext}'."
        )

    filepath = os.path.join(SCRATCH_DIR, filename)
    if not os.path.isfile(filepath):
        raise FileNotFoundError(f"Файл не найден:\n{filepath}")

    return filepath, filename


def plot_throughput(series_data, unit, filename, scheduler):
    """Строит график пропускной способности во времени в отдельном окне Matplotlib."""
    plt.figure(figsize=(9, 5))

    for ue_name, points in series_data.items():
        plt.plot(
            points["time"],
            points["values"],
            marker="o",
            markersize=3,
            label=ue_name,
        )

    title = f"Throughput ({filename})"
    if scheduler:
        title = f"Throughput — {scheduler} ({filename})"

    plt.title(title)
    plt.xlabel("Время симуляции (с)")
    plt.ylabel(f"Throughput ({unit})")
    plt.grid(True, alpha=0.4)
    plt.legend()
    plt.tight_layout()
    plt.show()


def main():
    root = tk.Tk()
    root.title("Scheduler GUI")
    root.resizable(False, False)

    format_var = tk.StringVar(value=".json")
    throughput_var = tk.BooleanVar(value=False)

    left_frame = tk.Frame(root, padx=12, pady=12)
    left_frame.pack(side=tk.LEFT, fill=tk.BOTH, anchor="n")

    tk.Label(left_frame, text="Формат файла:").pack(anchor="w")
    tk.Radiobutton(left_frame, text=".json", variable=format_var, value=".json").pack(anchor="w")
    tk.Radiobutton(left_frame, text=".txt", variable=format_var, value=".txt").pack(anchor="w")

    tk.Label(left_frame, text="Имя файла:").pack(anchor="w", pady=(10, 2))
    filename_entry = tk.Entry(left_frame, width=28)
    filename_entry.pack(anchor="w")
    filename_entry.insert(0, "sample_throughput")

    tk.Label(
        left_frame,
        text="Пример: sample_throughput или sample_throughput.json",
        fg="gray",
    ).pack(anchor="w", pady=(3, 0))

    right_frame = tk.Frame(root, padx=12, pady=12)
    right_frame.pack(side=tk.RIGHT, fill=tk.BOTH, anchor="n")

    tk.Label(right_frame, text="Список графиков:").pack(anchor="w")
    tk.Checkbutton(
        right_frame,
        text="Throughput",
        variable=throughput_var,
    ).pack(anchor="w", pady=(4, 12))

    def on_draw_click():
        if not throughput_var.get():
            messagebox.showwarning("Внимание", "Выберите хотя бы один график в списке.")
            return

        selected_format = format_var.get()
        try:
            filepath, filename = resolve_filepath(filename_entry.get(), selected_format)
            if selected_format == ".json":
                series_data, unit, scheduler = load_json_metric(filepath, "throughput")
            else:
                series_data, unit, scheduler = load_txt_metric(filepath, "throughput")
        except Exception as error:
            messagebox.showerror("Ошибка", str(error))
            return

        plot_throughput(series_data, unit, filename, scheduler)

    tk.Button(
        right_frame,
        text="Отрисовать",
        width=16,
        command=on_draw_click,
    ).pack(anchor="w")

    root.mainloop()


if __name__ == "__main__":
    main()
