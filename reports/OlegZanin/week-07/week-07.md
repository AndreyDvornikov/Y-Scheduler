# Улучшение алгоритма планировщика SRPT в ns-3 (учёт радиоусловий CQI)

## 1. Суть проблемы

В первоначальной версии планировщика приоритет пользователей (`UE`) определялся исключительно по объёму данных в их буферах RLC:

$$M_i = \sum B_{\text{rem}}(i)$$

Сортировка выполнялась по возрастанию $M_i$ (`remainingBytesPerRnti`). Фактически это соответствовало политике **SRBS** (*Shortest Remaining Buffer Size*), а не истинному **SRPT** (*Shortest Remaining Processing Time*), так как не учитывалась пропускная способность радиоканала каждого пользователя.
Старая версия ставила первым **UE 1**, хотя **UE 2** способен освободить радиоресурсы почти в 5 раз быстрее.

---

## 2. Что было изменено

Для реализации корректного **SRPT** метрика приоритета изменена с объёма буфера $M_i$ на оценку оставшегося времени обслуживания $T_{\text{rem}}(i)$:

$$T_{\text{rem}}(i) = \frac{M_i}{R_i(\text{CQI}_i)}$$

### Основные изменения в логике планировщика

1. **Расчёт $M_i$ сохранён без изменений**:
   Суммирование `m_rlcTransmissionQueueSize`, `m_rlcRetransmissionQueueSize` и `m_rlcStatusPduSize` по всем логическим каналам пользователя в `remainingBytesPerRnti`.
2. **Добавлен расчёт скорости канала $R_i(\text{CQI}_i)$**:
   * Извлекается последний широкополосный CQI пользователя из `m_p10CqiRxed` и переводится в индекс модуляции и кодирования (`mcs`) через `m_amc->GetMcsFromCqi(...)`. Если CQI ещё не получен, используется `mcs = 0`.
   * Определяется число пространственных слоёв MIMO (`nLayer`) из `m_uesTxMode` через `TransmissionModesLayers::TxMode2LayerNum(...)` (с защитой `nLayer == 0 -> 1`).
   * Через `m_amc->GetDlTbSizeFromMcs(mcs, m_cschedCellConfig.m_dlBandwidth)` рассчитывается максимальный размер транспортного блока на всю полосу соты (в битах), переводится в байты (`/ 8`) и умножается на `nLayer`.
3. **Добавлен расчёт $T_{\text{rem}}(i)$**:
   Для каждого `rnti` вычисляется `remainingTimePerRnti[rnti] = static_cast<double>(remBytes) / rateBytesPerTti`.
4. **Обновлена сортировка `m_rlcBufferReq.sort`**:
   * Основной критерий: возрастание `remainingTimePerRnti` ($T_{\text{rem}}(a) < T_{\text{rem}}(b)$).
   * При равенстве времени: меньший остаток байт $M_i$ $\to$ меньший `m_rnti` $\to$ меньший `m_logicalChannelIdentity`.
5. **Блок выделения RBG (`rbgPerTb`) оставлен без изменений**:
   Подбор минимально необходимого количества ресурсных групп для выбранного UE уже учитывал `newDci.m_mcs` и `nLayer` при проверке `bytesPerLayer`.

---

## 3. Изменения в коде

### Добавленный расчёт $T_{\text{rem}}(i)$

```cpp
// 1. Расчет остатка данных UE M_i (в байтах)
std::map<uint16_t, uint32_t> remainingBytesPerRnti;
for (const auto& req : m_rlcBufferReq)
{
    remainingBytesPerRnti[req.m_rnti] += req.m_rlcTransmissionQueueSize +
                                         req.m_rlcRetransmissionQueueSize +
                                         req.m_rlcStatusPduSize;
}

// 2. Расчет метрики SRPT: T_rem(i) = M_i / R_i(CQI_i)
std::map<uint16_t, double> remainingTimePerRnti;
for (const auto& [rnti, remBytes] : remainingBytesPerRnti)
{
    // Определяем MCS по последнему CQIб, если CQI еще не пришел, берем mcs = 0
    int mcs = 0;
    auto itCqi = m_p10CqiRxed.find(rnti);
    if (itCqi != m_p10CqiRxed.end())
    {
        mcs = m_amc->GetMcsFromCqi(itCqi->second);
    }

    // Учитываем число MIMO-слоев
    uint8_t nLayer = 1;
    auto itTxMode = m_uesTxMode.find(rnti);
    if (itTxMode != m_uesTxMode.end())
    {
        nLayer = TransmissionModesLayers::TxMode2LayerNum(itTxMode->second);
        if (nLayer == 0)
        {
            nLayer = 1;
        }
    }

    // Максимальная скорость UE за 1 TTI (байт/мс) на всю полосу DL
    const uint32_t tbBytesFullBw =
        static_cast<uint32_t>(m_amc->GetDlTbSizeFromMcs(mcs, m_cschedCellConfig.m_dlBandwidth) / 8);
    const double rateBytesPerTti =
        static_cast<double>(std::max<uint32_t>(1, tbBytesFullBw * nLayer));

    remainingTimePerRnti[rnti] = static_cast<double>(remBytes) / rateBytesPerTti;
}
```

### Обновлённая сортировка очереди

```cpp
// 3. Выбор UE по возрастанию T_rem(i) (SRPT)
m_rlcBufferReq.sort(
    [&remainingTimePerRnti, &remainingBytesPerRnti](
        const FfMacSchedSapProvider::SchedDlRlcBufferReqParameters& a,
        const FfMacSchedSapProvider::SchedDlRlcBufferReqParameters& b) {
        const double ta = remainingTimePerRnti.at(a.m_rnti);
        const double tb = remainingTimePerRnti.at(b.m_rnti);
        if (ta != tb)
        {
            return ta < tb;
        }
        const uint32_t ra = remainingBytesPerRnti.at(a.m_rnti);
        const uint32_t rb = remainingBytesPerRnti.at(b.m_rnti);
        if (ra != rb)
        {
            return ra < rb;
        }
        if (a.m_rnti != b.m_rnti)
        {
            return a.m_rnti < b.m_rnti;
        }
        return a.m_logicalChannelIdentity < b.m_logicalChannelIdentity;
    });
```

---

## 4. Ожидаемый эффект от улучшения

* **Корректная реализация теории SRPT**: учитывается не только объём работы в байтах, но и реальная скорость обслуживания пользователя в радиоканале.
* **Снижение среднего времени завершения потоков (Flow Completion Time, FCT)**: пользователи с хорошим каналом и малым временем передачи не блокируются пользователями с плохим CQI.
* **Повышение спектральной эффективности соты**: приоритетное обслуживание быстрых соединений уменьшает долю TTI, расходуемых на низкие MCS.
* **Устойчивость к граничным случаям**: предусмотрена корректная работа при отсутствии первых CQI-отчётов, разных режимах MIMO и защите от деления на ноль.