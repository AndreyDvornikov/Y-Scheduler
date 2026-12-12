# Отчёт за Неделю 06: Реализация планировщика SRPT на основе RR в ns-3

## 1. Цель работы

Реализовать в файле `srpt-ff-mac-scheduler.cc` логику планировщика SRPT для даунлинка на основе реализации Round Robin (`rr-ff-mac-scheduler.cc`): перенести без изменений всё, что не связано с выбором UE и распределением ресурсов, и заново написать сами правила обслуживания.

## 2. Выбор RR в качестве основы

RR выбран основой, поскольку его механизм распределения ресурсов прост, а всё остальное (SAP, CQI, HARQ, RACH, формирование DCI, аплинк) уже отлажено в составе ns-3.

Результат построчного сравнения с RR (после замены имён `Rr` на `Srpt`):

- в RR 1832 строки, в SRPT 1808;
- без изменений сохранено 1752 строки RR (около 95,6%);
- новых или изменённых строк около 56 (около 3% файла), всего 21 изменённый фрагмент;
- по сути изменён один метод, `DoSchedDlTriggerReq`, и убраны связанные с кольцевым обходом элементы RR.

## 3. Разделение используемых механизмов

| Механизм | Подход к реализации |
|---|---|
| Взаимодействие с MAC-уровнем через SAP | Взято из RR |
| Получение информации о буферах RLC (`DoSchedDlRlcBufferReq`, `m_rlcBufferReq`) | Взято из RR |
| Получение и обработка CQI | Взято из RR |
| Обработка HARQ (процессы, таймеры, ретрансмиссии) | Взято из RR |
| Формирование DCI и транспортных блоков | Взято из RR (число RBG на блок задаётся логикой SRPT) |
| RACH, BSR, SR | Взято из RR |
| Планирование аплинка (`DoSchedUlTriggerReq`) | Взято из RR |
| Расчёт остатка данных UE | Реализовано самостоятельно |
| Выбор UE для передачи | Реализовано самостоятельно |
| Распределение RBG между UE | Реализовано самостоятельно |

## 4. Что изменено в коде

### 4.1. Конструктор

```cpp
SrptFfMacScheduler::SrptFfMacScheduler()
    : m_cschedSapUser(nullptr),
      m_schedSapUser(nullptr),
      m_ffrSapUser(nullptr),
      m_ffrSapProvider(nullptr),
      m_nextRntiUl(0)
{
    m_amc = CreateObject<LteAmc>();
    m_cschedSapProvider = new MemberCschedSapProvider<SrptFfMacScheduler>(this);
    m_schedSapProvider = new MemberSchedSapProvider<SrptFfMacScheduler>(this);
}
```

Из списка инициализации убрано `m_nextRntiDl(0)`: в RR это указатель кругового обхода, SRPT его не использует.

### 4.2. Освобождение UE (`DoCschedUeReleaseReq`)

Удалён блок, который в RR сбрасывает указатель кругового обхода при удалении UE:

```cpp
// удалено, было в RR
if (m_nextRntiDl == params.m_rnti)
{
    m_nextRntiDl = 0;
}
```

Блок для `m_nextRntiUl` оставлен, так как аплинк не менялся.

### 4.3. Удалена функция сортировки `SortRlcBufferReq`

В RR список буферов сортируется по номеру UE:

```cpp
// удалено, было в RR
bool
RrFfMacScheduler::SortRlcBufferReq(FfMacSchedSapProvider::SchedDlRlcBufferReqParameters i,
                                   FfMacSchedSapProvider::SchedDlRlcBufferReqParameters j)
{
    return i.m_rnti < j.m_rnti;
}
```

SRPT нужна сортировка по остатку данных на уровне UE (сумма по всем его логическим каналам). Статическая функция без состояния такой суммы не знает, поэтому сортировка перенесена внутрь `DoSchedDlTriggerReq`.

### 4.4. Расчёт остатка данных и сортировка UE

```cpp
std::map<uint16_t, uint32_t> remainingBytesPerRnti;
for (const auto& req : m_rlcBufferReq)
{
    remainingBytesPerRnti[req.m_rnti] += req.m_rlcTransmissionQueueSize +
                                         req.m_rlcRetransmissionQueueSize +
                                         req.m_rlcStatusPduSize;
}
m_rlcBufferReq.sort(
    [&remainingBytesPerRnti](const FfMacSchedSapProvider::SchedDlRlcBufferReqParameters& a,
                             const FfMacSchedSapProvider::SchedDlRlcBufferReqParameters& b) {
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

Как это работает:

- Для каждого UE суммируются очередь новых данных, очередь ретрансмиссий и размер статус-PDU по всем его логическим каналам. Это и есть «остаток» UE. Сумма хранится в `uint32_t`, так как размеры очередей 32-битные.
- Список сортируется по остатку по возрастанию: UE с самым маленьким остатком оказывается первым. Это и есть правило SRPT.
- При равных остатках порядок задают RNTI, затем LCID. Благодаря этому порядок детерминирован, а все каналы одного UE идут подряд (условие, на которое рассчитан остальной код RR).

### 4.5. Начало цикла распределения: обход по порядку вместо кругового

```cpp
NS_LOG_INFO(this << " Flows to be transmitted " << nflows);
int rbgAllocated = 0;

it = m_rlcBufferReq.begin();
while (it != m_rlcBufferReq.end())
{
    auto itLcRnti = lcActivesPerRnti.find((*it).m_rnti);
    auto itRnti = rntiAllocated.find((*it).m_rnti);
    if ((itLcRnti == lcActivesPerRnti.end()) || (itRnti != rntiAllocated.end()))
    {
        // skip this RNTI (no active queue or yet allocated for HARQ)
        uint16_t rntiDiscarded = (*it).m_rnti;
        while (it != m_rlcBufferReq.end() && (*it).m_rnti == rntiDiscarded)
        {
            it++;
        }
        continue;
    }
    ...
```

В RR перед циклом около 30 строк выбирают точку старта по `m_nextRntiDl`, а сам цикл `do { ... } while (...)` идёт по кругу и при достижении конца списка возвращается к началу. В SRPT всё проще: обход начинается с первого элемента отсортированного списка и идёт к концу. UE без активной очереди или уже получившие ресурсы под ретрансмиссию HARQ пропускаются. Из внутренних циклов убраны проверки перехода к началу списка.

### 4.6. Расчёт числа RBG для UE

В RR все активные UE делят свободные RBG поровну (`rbgPerTb = свободные RBG / число UE`). В SRPT каждому UE выдаётся ровно столько RBG, сколько нужно для опустошения его очереди:

```cpp
const uint32_t bytesPerLayer =
    (remainingBytesPerRnti.at((*it).m_rnti) + nLayer - 1) / nLayer;
const int rbgFree = rbgNum - rbgAllocatedNum;
int rbgPerTb = 1;
while (rbgPerTb < rbgFree &&
       static_cast<uint32_t>(
           m_amc->GetDlTbSizeFromMcs(newDci.m_mcs.at(0), rbgPerTb * rbgSize) / 8) <
           bytesPerLayer)
{
    rbgPerTb++;
}
int tbSize = (m_amc->GetDlTbSizeFromMcs(newDci.m_mcs.at(0), rbgPerTb * rbgSize) / 8);
```

Как это работает:

- `bytesPerLayer` это остаток UE, поделённый между слоями (при MIMO каждый слой несёт PDU одного размера).
- Начиная с одного RBG, число блоков увеличивается, пока размер транспортного блока (по MCS этого UE, из CQI) меньше остатка и пока остаются свободные RBG.
- Итог: короткий UE занимает мало RBG и освобождает остальные следующему. Длинный UE забирает всё, что осталось.
- Дальше код RR (формирование DCI, битовой маски RBG, PDU для RLC) работает как раньше, потому что принимает те же `rbgPerTb` и `tbSize`.

### 4.7. Завершение цикла

```cpp
        ret.m_buildDataList.push_back(newEl);
        if (rbgAllocatedNum == rbgNum)
        {
            break; // no more RBG to be allocated
        }
    }
```

Из RR удалены запоминание последнего обслуженного UE (`m_nextRntiDl = newEl.m_rnti;`) и условие `while ((*it).m_rnti != m_nextRntiDl)`. Цикл теперь заканчивается либо когда все RBG распределены, либо когда закончился список UE.

### 4.8. Мелкие правки

- Убрана директива `#include <climits>`: она нужна была для `INT_MAX` в RR, в SRPT константа не используется.
- В комментарии «Not used by RR Scheduler» заменено на «SRPT».
- В сообщении об ошибке в `DoSchedUlCqiInfoReq` вместо `PfFfMacScheduler` указано `SrptFfMacScheduler`.

## 5. Что осталось без изменений

Всё остальное перенесено из RR как есть: приём конфигурации соты, UE и логических каналов, обработка отчётов RLC, CQI, BSR, SR, RACH, управление процессами HARQ и их таймерами, формирование DCI и PDU, и весь аплинк.

## 6. Изменения в CMake

В файл `src/lte/CMakeLists.txt` добавлены две строки, без которых новый планировщик не попадает в сборку модуля LTE:

```cmake
# в списке source_files
model/srpt-ff-mac-scheduler.cc

# в списке header_files
model/srpt-ff-mac-scheduler.h
```

## 7. Результат проверки

- [x] Проект собирается без ошибок `./ns3 build`.
- [x] Тесты проходят без ошибок `./test.py`
- [x] Сценарий `lena-simple-epc` запускается с планировщиком SRPT (`--ns3::LteHelper::Scheduler=ns3::SrptFfMacScheduler`).
- [ ] Порядок обслуживания UE подтвердить.
- [ ] Сравнить SRPT с RR, PF и Best CQI на сценарии с потоками разного размера.

## 8. Ограничения

- Под остатком понимается размер очереди в RLC-буфере, а не размер всего потока: MAC не знает, сколько данных осталось у приложения. Реализация является приближением SRPT («наименьшая очередь первой»).
- Размер RLC-буфера ограничен, поэтому большие потоки выглядят для планировщика одинаково длинными.
- Аплинк работает как в RR.

## 9. Вывод

Реализация SRPT получена из реализации RR заменой одной части: логики выбора UE и распределения RBG в `DoSchedDlTriggerReq`. Остальные около 96% кода перенесены без изменений. Планировщик добавлен в сборку двумя строками в `CMakeLists.txt`, проект собирается и запускается в сценарии `lena-simple-epc`.