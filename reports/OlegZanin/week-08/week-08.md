# Неделя 8. Исправление дефектов планировщика SRPT в ns-3 (HARQ, полоса пропускания и учёт очередей RLC)

На текущей неделе были разобраны и устранены три проблемы, выявленные в ходе анализа работы планировщика `SrptFfMacScheduler` (`ns-3.43/src/lte/model/srpt-ff-mac-scheduler.cc`):

* **Issue #6**: *Resource allocation may occur in case of HARQ*
* **Issue #5**: *Mismatch between calculated and available bandwidth*
* **Issue #4**: *Incorrect queue balance update*

---

## 1. Issue #6 — Ложное выделение ресурсов при отложенной HARQ-ретрансмиссии

### Суть проблемы

В методе `DoSchedDlTriggerReq` при обработке DL HARQ-фидбека (NACK) планировщик сначала пытается переиспользовать исходные ресурсные группы (`RBG`), а если они заняты — найти свободные `RBG` для повторной передачи.

Если свободных `RBG` недостаточно ($j \neq \text{dciRbg.size()}$), запрос сохраняется в буфер отложенных ретрансмиссий `dlInfoListUntxed` для обслуживания в следующем TTI. Однако в ветке `else` отсутствовал оператор `continue`:

1. Выполнение цикла продолжалось, и ниже формировался элемент `BuildDataListElement_s` со старой маской `dci.m_rbBitmap`, уже занятой другими передачами.
2. Инкрементировался счётчик версий избыточности `m_rv` (приближая процесс к принудительному сбросу при `rv == 3` без реальной передачи).
3. Сбрасывался таймер HARQ-процесса, а `rnti` добавлялся в `rntiAllocated`.

### Что было изменено

В конец ветки `else` после помещения элемента в `dlInfoListUntxed` добавлен `continue;`, что полностью соответствует стандартной логике планировщиков ns-3 (`RrFfMacScheduler`, `PfFfMacScheduler`).

### Изменения в коде

```cpp
                if (j == dciRbg.size())
                {
                    // find new RBGs -> update DCI map
                    uint32_t rbgMask = 0;
                    for (std::size_t k = 0; k < dciRbg.size(); k++)
                    {
                        rbgMask = rbgMask + (0x1 << dciRbg.at(k));
                        NS_LOG_INFO(this << " New allocated RBG " << dciRbg.at(k));
                        rbgAllocatedNum++;
                    }
                    dci.m_rbBitmap = rbgMask;
                    rbgMap = rbgMapCopy;
                }
                else
                {
                    // HARQ retx cannot be performed on this TTI -> store it
                    dlInfoListUntxed.push_back(m_dlInfoListBuffered.at(i));
                    NS_LOG_INFO(this << " No resource for this retx -> buffer it");
                    continue; //<- добавлено
                }
```

---

## 2. Issue #5 — Несоответствие расчётной и фактически доступной полосы

### Суть проблемы

В ns-3 при распределении ресурсов типа 0 (LTE Type 0) количество доступных `RBG` вычисляется целочисленным делением:

$$N_{\text{RBG}} = \left\lfloor \frac{B_{\text{DL}}}{S_{\text{RBG}}} \right\rfloor$$

Если ширина полосы $B_{\text{DL}}$ не кратна размеру группы $S_{\text{RBG}}$ (например, при 15, 25, 50 или 75 PRB), крайняя неполная группа PRB планировщиком не распределяется (для её полноценного использования требуется доработка PHY-слоя ns-3). Таким образом, фактически распределяемая полоса составляет:

$$B_{\text{eff}} = N_{\text{RBG}} \cdot S_{\text{RBG}}$$

Однако при расчёте метрики SRPT $T_{\text{rem}}(i) = \frac{M_i}{R_i(\text{CQI}_i)}$ скорость $R_i$ вычислялась по полной ширине полосы `m_cschedCellConfig.m_dlBandwidth` ($B_{\text{DL}}$), а не по реально доступному числу блоков $B_{\text{eff}}$. Из-за нелинейности таблицы TBS (`LteAmc::GetDlTbSizeFromMcs`) это вносило расхождение между расчётной полосой при сортировке приоритетов и фактической полосой при выдаче RBG.

### Что было изменено

В качестве первого шага (без модификации PHY-уровня ns-3) расчёт максимального размера транспортного блока `tbBytesFullBw` для приоритета SRPT переведён на фактически распределяемую полосу `rbgNum * rbgSize`.

### Изменения в коде

```cpp
        const uint32_t tbBytesFullBw =
            static_cast<uint32_t>(m_amc->GetDlTbSizeFromMcs(mcs, rbgNum * rbgSize) / 8);
        const double rateBytesPerTti = static_cast<double>(std::max<uint32_t>(1, tbBytesFullBw * nLayer)); // обновлено
        remainingTimePerRnti[rnti] = static_cast<double>(remBytes) / rateBytesPerTti;
```

---

## 3. Issue #4 — Некорректное обновление баланса очереди RLC

### Суть проблемы

После выделения квоты `rlcPduSize = tbSize / lcNum` планировщик обновляет локальную оценку размера очереди в методе `UpdateDlRlcBufferInfo`. Для **SRPT** точность этой оценки критична, так как именно от неё зависит приоритет на следующем TTI. Были выявлены две ошибки:

1. **Беззнаковое переполнение при малой квоте (`size <= rlcOverhead`)**:
   Если выделенный транспортный блок делится на несколько логических каналов и каждому достаётся квота меньше размера заголовка (например, 3 канала по 100 байт, `tbSize = 4` байта $\Rightarrow$ `size = 1` байт при `rlcOverhead = 2`), разность `size - rlcOverhead` в беззнаковой арифметике переполняется:
   $$1 - 2 \equiv 2^{32} - 1 = 4\,294\,967\,295$$
   В результате условие `m_rlcTransmissionQueueSize <= size - rlcOverhead` становится истинным, и планировщик обнуляет все три локальные очереди, хотя RLC UM при такой квоте физически не может передать ни одного байта данных.

2. **«Зависание» остатка в 2 байта при работе с RLC UM**:
   Модуль `LteRlcUm` в отчётах о состоянии буфера (`DoReportBufferStatus`) уже включает оценку заголовков (по 2 байта на SDU). Например, для пакета в 100 байт сообщается размер очереди 102 байта. При выделении `size = 102` байт `LteRlcUm` полностью опустошает буфер (и не отправляет новый BSR при пустой очереди), однако `UpdateDlRlcBufferInfo` вычитал лишь `size - 2 = 100` байт. Оставшиеся в локальном состоянии 2 «фантомных» байта давали пустому UE минимальный $T_{\text{rem}}(i)$ и наивысший приоритет SRPT на следующем TTI, приводя к холостому расходу ресурсов.

### Что было изменено

В `UpdateDlRlcBufferInfo` в ветке обновления очереди передачи (`m_rlcTransmissionQueueSize > 0`):

1. Добавлен порог минимального заголовка `minHeader` (`4` байта для SRB1 с `lcid == 1`, `2` байта для остальных каналов) и ранняя проверка `if (size <= minHeader) return;`: при квоте, не позволяющей передать полезную нагрузку, очередь не модифицируется, а беззнаковое переполнение исключено.
2. Учёт заголовка `rlcOverhead` сохранён только для сигнальных каналов SRB1/SRB2 (`lcid <= 2`, использующих RLC AM). Для каналов данных DRB (`lcid >= 3`, по умолчанию работающих в режиме RLC UM) принято `rlcOverhead = 0`, поскольку заголовки уже учтены в переданном размере очереди.

### Изменения в коде

```cpp
            else if ((*it).m_rlcTransmissionQueueSize > 0)
            {
                uint32_t minHeader = (lcid == 1) ? 4 : 2;
                if (size <= minHeader)
                {
                    return;
                }
                uint32_t rlcOverhead = (lcid <= 2) ? minHeader : 0;
                // update transmission queue
                if ((*it).m_rlcTransmissionQueueSize <= size - rlcOverhead)
                {
                    (*it).m_rlcTransmissionQueueSize = 0;
                }
                else
                {
                    (*it).m_rlcTransmissionQueueSize -= size - rlcOverhead;
                }
            }
```

---

## 4. Итоговый эффект от исправлений

* **Корректная обработка HARQ**: исключена генерация ошибочных DCI с конфликтующими RBG и преждевременное исчерпание попыток ретрансмиссии при нехватке ресурсов в TTI.
* **Согласованность расчёта приоритета SRPT с доступными ресурсами**: оценка времени передачи $T_{\text{rem}}(i)$ выполняется по фактически распределяемому числу PRB (`rbgNum * rbgSize`).
* **Точный учёт остатка очередей**: устранены как ложное обнуление очередей при дроблении малых транспортных блоков, так и «фантомные» 2-байтовые остатки в RLC UM, искажавшие порядок обслуживания в SRPT.