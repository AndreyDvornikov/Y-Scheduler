# Спецификация модуля планировщика SRPT (`srpt-ff-mac-scheduler`)

> Проект: Y-Scheduler  
> Разработка архитектуры: Андрей Дворников (`@AndreyDvornikov`)  
> Реализация: Олег Занин (`@o1egat0r`)  
> Файлы реализации: `ns-3.43/src/lte/model/srpt-ff-mac-scheduler.h`, `ns-3.43/src/lte/model/srpt-ff-mac-scheduler.cc`

---

## 1. Зачем этот модуль в проекте и границы версии

Стандартные планировщики LTE в `ns-3` (Round Robin, Proportional Fair) не учитывают задержку в очередях и время доставки сообщений (Flow Completion Time). Из-за этого короткие пакеты (мессенджеры, веб-запросы, подтверждения TCP) простаивают в буферах наравне с большими файлами.

Алгоритм **SRPT (Shortest Remaining Processing Time)** отдаёт приоритет тем абонентам, у которых осталось передать меньше всего данных. Математически доказано (Schrage, 1968), что этот подход обеспечивает минимальную среднюю задержку среди всех алгоритмов планирования. В сотовых сетях перенос SRPT на MAC-уровень позволяет базовой станции быстро очищать буферы коротких очередей и разгружать соту (Sadiq & de Veciana, 2010).

Модуль `SrptFfMacScheduler` реализует базовый чистый SRPT для нисходящего канала (Downlink) в симуляторе `ns-3.43`.

**Входит в текущую версию:**
- Планирование для нисходящего канала (**Downlink, DL**).
- Наследование от `FfMacScheduler` и работа через стандартные интерфейсы SAP (по аналогии с Round Robin).
- Получение объёмов буферов из отчётов RLC (`SchedDlRlcBufferReq`).
- Сортировка активных абонентов каждый TTI (1 мс) по возрастанию оставшегося времени передачи ($T_{\text{rem}} = M_i / R_i(\text{CQI}_i) \to \min$).
- Последовательное выделение ресурсных блоков (RBG) абонентам с наивысшим приоритетом до очистки их очереди либо исчерпания полосы соты.
- Расчёт схемы модуляции (MCS) и размера блока (TBS) по базовому широкополосному качеству канала (Wideband CQI).
- Формирование управляющих команд DCI и передача их на уровень MAC/PHY.

**Оставляем на потом:**
- Разработка модифицированной версии планировщика (следующий этап проекта).

---

## 2. Контракты и форматы данных

### 2.1. Интерфейсы ns-3 (FF-MAC SAP)
Планировщик взаимодействует с базовой станцией eNodeB через стандартные точки доступа:
- `m_schedSapProvider` / `m_schedSapUser` — передача данных планирования каждый TTI (буферы, CQI, HARQ, команды DCI).
- `m_cschedSapProvider` / `m_cschedSapUser` — настройка конфигурации соты (ширина полосы, число доступных RBG).

### 2.2. Входные структуры данных

1. **Запрос статуса буфера RLC (`SchedDlRlcBufferReqParameters`):**
   ```cpp
   uint16_t m_rnti;                      // Номер абонента в соте (RNTI)
   uint8_t  m_logicalChannelIdentity;   // Номер логического канала (LCID)
   uint32_t m_rlcTransmissionQueueSize;  // Новые байты в очереди
   uint32_t m_rlcRetransmissionQueueSize;// Байты для повторной отправки
   uint16_t m_rlcStatusPduSize;          // Служебные байты RLC
   ```
   **Полный остаток байт для передачи:**
   $$B_{\text{rem}} = m\_rlcTransmissionQueueSize + m\_rlcRetransmissionQueueSize + m\_rlcStatusPduSize$$

2. **Отчёт о качестве радиоканала (`SchedDlCqiInfoReqParameters`):**
   ```cpp
   struct CqiListElement_s {
       uint16_t m_rnti;
       CqiType_e m_cqiType;          // P10 (широкополосный)
       std::vector<uint8_t> m_wbCqi; // Индекс качества канала (0..15)
   };
   ```

### 2.3. Выходные структуры данных (`SchedDlConfigIndParameters`)
Каждый TTI планировщик возвращает массив команд управления DCI:
```cpp
struct BuildDataListElement_s {
    uint16_t m_rnti;                     // Кому выделены ресурсы
    std::vector<uint8_t> m_dci;          // Маска выделенных блоков RBG
    std::vector<RlcPduListElement_s> m_rlcPduList; // Квота байт для канала
    std::vector<TbAllocation_s> m_tbAllocations;   // Размер блока (TBS), модуляция (MCS)
};
```

---

## 3. Архитектура и логика работы

### 3.1. Хранение состояния очередей

Внутри класса `SrptFfMacScheduler` ведутся две таблицы:
```cpp
struct SrptFlowDesc {
    uint16_t rnti;
    uint8_t  lcid;
    uint32_t remainingBytes; // Сколько байт осталось передать
    Time     lastQueueUpdate;// Время последнего обновления статуса
};

// Таблица очередей: RNTI -> (LCID -> информация о потоке)
std::map<uint16_t, std::map<uint8_t, SrptFlowDesc>> m_rlcBufferReq;

// Таблица последних CQI: RNTI -> Wideband CQI
std::map<uint16_t, uint8_t> m_wbCqiMap;
```

### 3.2. Логика работы за 1 TTI (1 мс)

1. **Проверка повторов HARQ:** пакеты, не дошедшие в прошлые такты (NACK), обслуживаются в первую очередь.
2. **Фильтрация:** отбираются только абоненты с непустыми буферами ($B_{\text{rem}} > 0$).
3. **Сортировка по SRPT:** для каждого абонента вычисляется суммарный остаток байт $M_i = \sum B_{\text{rem}}(i)$ и текущая достижимая скорость $R_i(\text{CQI}_i)$ (байт на 1 RBG при его $\text{MCS}$). Абоненты упорядочиваются по возрастанию оставшегося времени передачи:
   $$T_{\text{rem}}(i) = \frac{M_i}{R_i(\text{CQI}_i)} \implies \text{RNTI}_a \prec \text{RNTI}_b \iff T_{\text{rem}}(a) < T_{\text{rem}}(b)$$
   *Если значения $T_{\text{rem}}$ равны:* первым обслуживается тот, чей буфер обновился раньше (FIFO).
4. **Выделение блоков RBG:**
   - Берётся первый абонент из отсортированного списка (наименьший $M_i$).
   - По его значению CQI определяется схема модуляции (MCS) и размер блока $\text{TBS}(k, \text{MCS})$ по таблицам 3GPP.
   - Абоненту выделяется минимальное число блоков $k$, достаточное для передачи всех его оставшихся байт: $\text{TBS}(k, \text{MCS}) \ge M_i$.
   - Если блоков в соте не хватает, абоненту отдаются все оставшиеся блоки.
   - Оставшиеся свободные блоки передаются следующему по списку абоненту.
5. **Отправка команд:** сформированный список DCI передаётся на уровень MAC/PHY.

### 3.3. Крайние случаи

1. **Буферы всех абонентов пусты:** планировщик завершает такт без выделения ресурсов.
2. **От абонента ещё не пришёл отчёт CQI:** используется резервный режим `MCS = 0` (QPSK).
3. **Одного блока RBG не хватает под минимальный пакет:** выделяется минимальное число блоков, необходимое для формирования транспортного блока.

---

## 4. Примеры стыковки с остальным кодом

### 4.1. Регистрация в ns-3 и вызов в сценарии
Класс регистрируется в системе типов ns-3:
```cpp
NS_OBJECT_ENSURE_REGISTERED(SrptFfMacScheduler);

TypeId
SrptFfMacScheduler::GetTypeId(void)
{
    static TypeId tid = TypeId("ns3::SrptFfMacScheduler")
        .SetParent<FfMacScheduler>()
        .SetGroupName("Lte")
        .AddConstructor<SrptFfMacScheduler>();
    return tid;
}
```

В сценарии моделирования (`ns-3.43/scratch/scenario-compare.cc`) планировщик подключается одной строкой:
```cpp
Ptr<LteHelper> lteHelper = CreateObject<LteHelper>();
lteHelper->SetSchedulerType("ns3::SrptFfMacScheduler");
```

### 4.2. Экспорт метрик для GUI (`docs/SPEC_GUI.md`)
Скрипт сценария сохраняет результаты в `ns-3.43/scratch/srpt_run.json` в формате GUI:
```json
{
  "metadata": {
    "scheduler": "SRPT",
    "num_ues": 5,
    "sim_time_s": 10.0
  },
  "metrics": {
    "throughput": {
      "unit": "Mbps",
      "time": [0.0, 0.5, 1.0],
      "series": {
        "UE_1": [0.0, 12.4, 0.0],
        "UE_2": [0.0, 0.0, 18.2]
      }
    }
  }
}
```

---

## 5. Проверка готовности (критерии приёмки)

1. **Сборка:** файлы `srpt-ff-mac-scheduler.h` и `.cc` компилируются через `./ns3 build` без ошибок и предупреждений.
2. **Старт:** симуляция с `ns3::SrptFfMacScheduler` запускается и завершается без падений (`assert`, `segfault`).
3. **Проверка логики SRPT:** при двух активных абонентах (например, 2 КБ у `UE_1` и 50 КБ у `UE_2`) в логах зафиксировано, что все доступные блоки получает `UE_1`, пока его буфер не обнулится, и только затем блоки переходят к `UE_2`.
4. **Устойчивость к паузам:** при отсутствии трафика симулятор стабильно отрабатывает пустые такты.
5. **Экспорт данных:** по завершении симуляции формируется файл метрик, который успешно открывается в `gui.py`.

---

## 6. Список литературы

1. **Schrage, L. E. (1968).** *A Proof of the Optimality of the Shortest Remaining Processing Time Discipline.* **Operations Research**, 16(3), 687–690.  
   *Математическое доказательство того, что обслуживание заявок с наименьшим оставшимся объёмом работы обеспечивает минимальное среднее время ожидания в очереди.*

2. **Bansal, N., & Harchol-Balter, M. (2001).** *Analysis of SRPT Scheduling: Investigating Unfairness.* **ACM SIGMETRICS**, 279–290.  
   *Доказательство того, что при интернет-трафике с преобладанием коротких сообщений приоритет маленьких пакетов не приводит к блокировке или катастрофическому голоданию больших файлов.*

3. **Sadiq, B., & de Veciana, G. (2010).** *Balancing SRPT Prioritization vs. Opportunistic Gain in Wireless Systems with Flow Dynamics.* **Proceedings of the 22nd International Teletraffic Congress (ITC 22)** (Best Paper Award).  
   *Ключевая работа по исследованию и адаптации алгоритма SRPT для радиоинтерфейса беспроводных и сотовых сетей связи.*
