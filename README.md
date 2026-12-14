# Y-Scheduler

Репозиторий проекта по исследованию и разработке алгоритмов планирования ресурсов (MAC Scheduler) в сетях LTE на базе симулятора ns-3.43

## Цели проекта

Разработка нового гибридного алгоритма планирования MAC-уровня LTE, который сохраняет преимущества SRPT, но лишён его характерных недостатков (голодание абонентов с большими объёмами данных)

## Задачи

1. **Исследование референсных алгоритмов**: зафиксировать метрики существующих планировщиков ns-3 (Round Robin, Proportional Fair, Best CQI).
2. **Анализ классического SRPT**: реализовать базовый вариант алгоритма, протестировать и зафиксировать слабые места.
3. **Разработка нового алгоритма**: спроектировать и реализовать модификацию, устраняющую найденные минусы SRPT без потери его скорости обработки очередей. 
4. **Сравнительное тестирование**: сопоставить разработанный алгоритм с референсными решениями и базовым SRPT.

## Команда проекта

<table>
  <tr>
    <td align="center" width="200px">
      <a href="https://github.com/sherokiddo">
        <img src="https://github.com/sherokiddo.png?size=110" width="100px" style="border-radius: 50%;" alt="Кирилл Брагин"/><br />
        <sub><b>Кирилл Брагин</b></sub>
      </a><br />
      <sub><code>@sherokiddo</code></sub><br />
      <p align="left"><sub>
        <b>Научный руководитель</b><br />
        Научное руководство<br />
        Консультирование команды
      </sub></p>
    </td>
    <td align="center" width="200px">
      <a href="https://github.com/AndreyDvornikov">
        <img src="https://github.com/AndreyDvornikov.png?size=110" width="100px" style="border-radius: 50%;" alt="Андрей Дворников"/><br />
        <sub><b>Андрей Дворников</b></sub>
      </a><br />
      <sub><code>@AndreyDvornikov</code></sub><br />
      <p align="left"><sub>
        <b>Team Lead</b><br />
        Руководство проектом<br />
        Разработка спецификаций<br />
        Code review и архитектура<br />
        Демонстрация результатов<br />
        R&D и специфические задачи проекта
      </sub></p>
    </td>
    <td align="center" width="200px">
      <a href="https://github.com/o1egat0r">
        <img src="https://github.com/o1egat0r.png?size=110" width="100px" style="border-radius: 50%;" alt="Олег Занин"/><br />
        <sub><b>Олег Занин</b></sub>
      </a><br />
      <sub><code>@o1egat0r</code></sub><br />
      <p align="left"><sub>
        <b>Core Developer</b><br />
        Реализация базового SRPT<br />
        Разработка гибридной версии<br />
        Интеграция с MAC/RLC ns-3<br />
        Оптимизация алгоритма
      </sub></p>
    </td>
    <td align="center" width="200px">
      <a href="https://github.com/SilverPulse">
        <img src="https://github.com/SilverPulse.png?size=110" width="100px" style="border-radius: 50%;" alt="Богдан Шаимов"/><br />
        <sub><b>Богдан Шаимов</b></sub>
      </a><br />
      <sub><code>@SilverPulse</code></sub><br />
      <p align="left"><sub>
        <b>GUI & Data Analysis</b><br />
        Разработка GUI анализатора<br />
        Обработка выходных метрик<br />
        Построение и анализ графиков<br />
        Валидация KPI симуляций
      </sub></p>
    </td>
  </tr>
</table>

## Структура репозитория

```text
Y-Scheduler/
├── docs/
│   ├── SPEC_SRPT.md                       # Спецификация базового планировщика SRPT
│   └── SPEC_SCRIPTS.md                    # Спецификация запуска и настройки сценариев
├── ns-3.43/
│   ├── scripts/
│   │   ├── run_sim.py                     # Обёртка запуска симуляций (CLI и TOML)
│   │   └── configs/mixed.toml             # Пример конфига со смешанным трафиком
│   ├── scratch/scenario-compare.cc        # Сценарий сравнения RR, PF и SRPT
│   └── src/lte/model/srpt-ff-mac-scheduler.{h,cc}
└── reports/                               # Еженедельные отчёты и презентации команды
```

## Запуск симуляций

Сценарий сравнения планировщиков запускается через `ns-3.43/scripts/run_sim.py` из корня проекта или из `ns-3.43/`.

Запуск по TOML-конфигу (с возможностью переопределения флагов из командной строки):

```bash
python3 ns-3.43/scripts/run_sim.py --config ns-3.43/scripts/configs/mixed.toml --scheduler srpt
```

Запуск напрямую через флаги CLI:

```bash
python3 ns-3.43/scripts/run_sim.py --scheduler rr --ues 4 --sim-time 2.0 --seed 1 --format json
```

Основные параметры:
- `--config` — путь к TOML-конфигу с секциями `[radio]` и `[[traffic]]`;
- `--scheduler` — планировщик (`rr`, `pf`, `srpt`);
- `--ues`, `--sim-time`, `--seed` — число абонентов, длительность (сек) и `RngRun`;
- `--format`, `--output` — формат (`json`, `txt`) и имя выходного файла в `ns-3.43/scratch/`.

Подробное описание формата TOML-конфигов, параметров радиосреды и трафика приведено в [docs/SPEC_SCRIPTS.md](docs/SPEC_SCRIPTS.md).

