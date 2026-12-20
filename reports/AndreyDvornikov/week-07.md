# Отчёт за 7 неделю

## 1. Трассировка буфера RLC

Добавил в базовый класс LteRlc источник трассировки BufferOccupancy для получения фактического размера очереди передачи по каждому абоненту. В файлах `ns-3.43/src/lte/model/lte-rlc.h` и `ns-3.43/src/lte/model/lte-rlc.cc` объявлено поле m_bufferOccupancyTrace с параметрами RNTI, LCID и текущим числом байт, зарегистрированное в GetTypeId рядом с TxPDU и RxPDU.

Подписка на стандартный отчёт DoReportBufferStatus в LteEnbMac не подходит для точного учёта времени активности очереди, так как режим LteRlcUm отправляет этот отчёт при поступлении пакета и по таймеру, но не уведомляет MAC при полном опустошении буфера до нуля. Поэтому вызовы m_bufferOccupancyTrace размещены непосредственно в `ns-3.43/src/lte/model/lte-rlc-um.cc`: в DoTransmitPdcpPdu после добавления пакета в очередь и в DoNotifyTxOpportunity после передачи данных в MAC.

## 2. Расчёт BufferOccupancy и BufferBasedThroughput

В `ns-3.43/scratch/scenario-compare.cc` подключил подписку на BufferOccupancy через Config::ConnectWithoutContext с задержкой 50 мс от старта симуляции, когда соединения RRC и каналы данных уже созданы. Перед подпиской формируется таблица соответствия между RNTI терминалов и их индексами в сценарии.

```mermaid
flowchart TD
    PDCP["DoTransmitPdcpPdu / DoNotifyTxOpportunity<br/>(LteRlcUm)"] --> Trace["m_bufferOccupancyTrace<br/>(rnti, lcid, m_txBufferSize)"]
    Trace --> Cb["OnBufferOccupancy<br/>(scenario-compare.cc)"]
    Cb --> Check{"Буфер был > 0?"}
    Check -->|Да| Acc["Накопить activeTime и<br/>площадь bufBytes * dt"]
    Check -->|Нет| Update["Обновить lastBufUpdateS и curBufBytes"]
    Acc --> Update
    Update --> Sample["SampleMetrics каждые 0.1 с"]
    Sample --> Out1["buffer_occupancy = bufByteS / intervalS"]
    Sample --> Out2["buffer_based_throughput = rxBits / activeTime"]
    Out1 --> File["Экспорт в json / txt"]
    Out2 --> File
```

На каждом событии изменения очереди функция OnBufferOccupancy вычисляет интервал времени с предыдущего обновления. Если в течение этого интервала в буфере оставались данные, длительность добавляется к счётчику активного времени, а произведение размера очереди на длительность суммируется для вычисления среднего заполнения. В функции SampleMetrics каждые 0.1 секунды дозаписывается остаток времени до границы окна, после чего рассчитываются средний размер буфера в байтах и пропускная способность за время непустой очереди в Мбит/с. Обе метрики добавлены в выгрузку json и txt, а итоговые значения за весь прогон выводятся в консоль.

Собрал модуль lte вместе с обновлённым планировщиком SRPT и прогнал сценарий по профилю `ns-3.43/scripts/configs/mixed.toml` с SRPT и Round Robin. Для SRPT и Round Robin получены одинаковые значения на этом профиле: UE_1 показал 1.024 Мбит/с за 0.1000 с активного буфера, UE_2 и UE_3 по 1.025 Мбит/с за 0.0999 с, UE_4 — 5.610 Мбит/с за 0.7986 с.

## 3. Спецификация алгоритма приоритизации SRPT

В спеке было указано два несоответствия реальной реализации. Первое — скорость $R_i$ описывалась как «байт на один RBG», хотя в коде берётся TB size на всю полосу (`GetDlTbSizeFromMcs(mcs, m_cschedCellConfig.m_dlBandwidth)`), умноженный на число слоёв MIMO. Второе — разрешение равенств $T_{\text{rem}}$ формулировалось как FIFO по временной метке, тогда как сортировка реализована через объём данных ($M_i$), затем RNTI, затем LCID. Поле `SrptFlowDesc::lastQueueUpdate` в структуре очереди отсутствует. Привёл хедер и SPEC_SRPT.md в соответствие с кодом.

Проверил тот же профиль `mixed.toml` — поведение не изменилось, метрики совпали с прогонами до исправлений.
