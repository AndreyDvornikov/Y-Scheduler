/*
 * Сценарий сравнения LTE-планировщиков (RR, PF, SRPT) с настройкой
 * радиоусловий, геометрии, трафика и выгрузкой метрик по SPEC_GUI.md.
 *
 * Дворников Андрей, 2026
 */

#include "ns3/applications-module.h"
#include "ns3/core-module.h"
#include "ns3/internet-module.h"
#include "ns3/lte-module.h"
#include "ns3/mobility-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("ScenarioCompare");

namespace
{

struct UeTrafficConfig
{
    uint32_t packetSize = 1024;
    uint64_t totalBytes = 0;
    double intervalMs = 10.0;
    double startS = 0.2;
};

struct MetricsCollector
{
    uint32_t numUes = 0;
    double intervalS = 0.1;
    std::vector<double> timePoints;
    std::vector<std::vector<double>> throughputMbps;
    std::vector<std::vector<double>> delayMs;
    std::vector<std::vector<double>> bufferOccupancyBytes;
    std::vector<std::vector<double>> bufferBasedThroughputMbps;
    std::vector<uint64_t> binRxBytes;
    std::vector<double> binDelaySumMs;
    std::vector<uint64_t> binDelayCount;
    std::vector<uint32_t> curBufBytes;
    std::vector<double> lastBufUpdateS;
    std::vector<double> binActiveTimeS;
    std::vector<double> totalActiveTimeS;
    std::vector<double> binBufByteS;
    std::vector<double> ueDistanceM;
    std::vector<uint64_t> ueExpectedBytes;
    std::vector<uint64_t> ueTotalRxBytes;
    std::vector<double> ueStartS;
    std::vector<double> ueFirstRxS;
    std::vector<double> ueDoneS;
    std::map<uint16_t, uint32_t> rntiToUe;

    uint16_t dlBandwidthRb = 25;
    double trafficStartMinS = 0.0;
    Ptr<LteAmc> amc;
    uint64_t totalAllocatedPrb = 0;
    uint64_t totalTbBytes = 0;
    uint64_t mcsSum = 0;
    uint64_t mcsCount = 0;
    uint64_t activeTtiCount = 0;
    int64_t lastScheduledTti = -1;

    void Init(uint32_t n, double interval, uint16_t bwRb)
    {
        numUes = n;
        intervalS = interval;
        dlBandwidthRb = bwRb;
        amc = CreateObject<LteAmc>();
        throughputMbps.assign(n, {});
        delayMs.assign(n, {});
        bufferOccupancyBytes.assign(n, {});
        bufferBasedThroughputMbps.assign(n, {});
        binRxBytes.assign(n, 0);
        binDelaySumMs.assign(n, 0.0);
        binDelayCount.assign(n, 0);
        curBufBytes.assign(n, 0);
        lastBufUpdateS.assign(n, 0.0);
        binActiveTimeS.assign(n, 0.0);
        totalActiveTimeS.assign(n, 0.0);
        binBufByteS.assign(n, 0.0);
        ueDistanceM.assign(n, 0.0);
        ueExpectedBytes.assign(n, 0);
        ueTotalRxBytes.assign(n, 0);
        ueStartS.assign(n, 0.0);
        ueFirstRxS.assign(n, -1.0);
        ueDoneS.assign(n, -1.0);
    }
};

uint32_t
EstimatePrbFromTb(Ptr<LteAmc> amc, uint8_t mcs, uint16_t tbBytes, uint16_t maxRb)
{
    if (!amc || tbBytes == 0)
    {
        return 0;
    }
    for (uint16_t prb = 1; prb <= maxRb; ++prb)
    {
        if (static_cast<uint32_t>(amc->GetDlTbSizeFromMcs(mcs, prb) / 8) >= tbBytes)
        {
            return prb;
        }
    }
    return maxRb;
}

void
OnDlScheduling(MetricsCollector* col, DlSchedulingCallbackInfo info)
{
    const int64_t ttiKey =
        static_cast<int64_t>(info.frameNo) * 10 + static_cast<int64_t>(info.subframeNo);
    if (ttiKey != col->lastScheduledTti && (info.sizeTb1 > 0 || info.sizeTb2 > 0))
    {
        col->lastScheduledTti = ttiKey;
        col->activeTtiCount += 1;
    }

    uint32_t prb1 = 0;
    uint32_t prb2 = 0;
    if (info.sizeTb1 > 0)
    {
        prb1 = EstimatePrbFromTb(col->amc, info.mcsTb1, info.sizeTb1, col->dlBandwidthRb);
        col->totalTbBytes += info.sizeTb1;
        col->mcsSum += info.mcsTb1;
        col->mcsCount += 1;
    }
    if (info.sizeTb2 > 0)
    {
        prb2 = EstimatePrbFromTb(col->amc, info.mcsTb2, info.sizeTb2, col->dlBandwidthRb);
        col->totalTbBytes += info.sizeTb2;
        col->mcsSum += info.mcsTb2;
        col->mcsCount += 1;
    }
    col->totalAllocatedPrb += std::max(prb1, prb2);
}

void
OnBufferOccupancy(MetricsCollector* col, uint16_t rnti, uint8_t /*lcid*/, uint32_t bytes)
{
    auto it = col->rntiToUe.find(rnti);
    if (it == col->rntiToUe.end())
    {
        return;
    }
    const uint32_t u = it->second;
    const double nowS = Simulator::Now().GetSeconds();
    const double dt = nowS - col->lastBufUpdateS[u];
    if (dt > 0.0 && col->curBufBytes[u] > 0)
    {
        col->binActiveTimeS[u] += dt;
        col->totalActiveTimeS[u] += dt;
        col->binBufByteS[u] += static_cast<double>(col->curBufBytes[u]) * dt;
    }
    col->lastBufUpdateS[u] = nowS;
    col->curBufBytes[u] = bytes;
}

void
ConnectRlcBufferTraces(MetricsCollector* col, NetDeviceContainer ueLteDevs)
{
    for (uint32_t u = 0; u < ueLteDevs.GetN(); ++u)
    {
        Ptr<LteUeNetDevice> ueDev = DynamicCast<LteUeNetDevice>(ueLteDevs.Get(u));
        if (ueDev && ueDev->GetRrc())
        {
            col->rntiToUe[ueDev->GetRrc()->GetRnti()] = u;
        }
    }
    Config::ConnectWithoutContext(
        "/NodeList/*/DeviceList/*/LteEnbRrc/UeMap/*/DataRadioBearerMap/*/LteRlc/BufferOccupancy",
        MakeBoundCallback(&OnBufferOccupancy, col));
}

void
OnRxPacket(MetricsCollector* col, uint32_t ueIdx, Ptr<const Packet> packet, const Address&)
{
    const double nowS = Simulator::Now().GetSeconds();
    const uint32_t sz = packet->GetSize();
    col->binRxBytes[ueIdx] += sz;
    col->ueTotalRxBytes[ueIdx] += sz;
    if (col->ueFirstRxS[ueIdx] < 0.0)
    {
        col->ueFirstRxS[ueIdx] = nowS;
    }
    if (col->ueExpectedBytes[ueIdx] > 0 && col->ueDoneS[ueIdx] < 0.0 &&
        col->ueTotalRxBytes[ueIdx] >= col->ueExpectedBytes[ueIdx])
    {
        col->ueDoneS[ueIdx] = nowS;
    }
    SeqTsHeader seqTs;
    if (packet->PeekHeader(seqTs) > 0)
    {
        const double dMs = (Simulator::Now() - seqTs.GetTs()).GetSeconds() * 1000.0;
        if (dMs >= 0.0)
        {
            col->binDelaySumMs[ueIdx] += dMs;
            col->binDelayCount[ueIdx] += 1;
        }
    }
}

void
SampleMetrics(MetricsCollector* col, double simTime)
{
    const double nowS = Simulator::Now().GetSeconds();
    col->timePoints.push_back(nowS);

    for (uint32_t u = 0; u < col->numUes; ++u)
    {
        const double dt = nowS - col->lastBufUpdateS[u];
        if (dt > 0.0 && col->curBufBytes[u] > 0)
        {
            col->binActiveTimeS[u] += dt;
            col->totalActiveTimeS[u] += dt;
            col->binBufByteS[u] += static_cast<double>(col->curBufBytes[u]) * dt;
        }
        col->lastBufUpdateS[u] = nowS;

        double thr = 0.0;
        double dly = 0.0;
        double bufOcc = 0.0;
        double bufThr = 0.0;
        if (nowS > 0.0)
        {
            thr = (static_cast<double>(col->binRxBytes[u]) * 8.0) / (col->intervalS * 1e6);
            if (col->binDelayCount[u] > 0)
            {
                dly = col->binDelaySumMs[u] / static_cast<double>(col->binDelayCount[u]);
            }
            bufOcc = col->binBufByteS[u] / col->intervalS;
            if (col->binActiveTimeS[u] > 0.0)
            {
                bufThr =
                    (static_cast<double>(col->binRxBytes[u]) * 8.0) / (col->binActiveTimeS[u] * 1e6);
            }
        }
        col->throughputMbps[u].push_back(thr);
        col->delayMs[u].push_back(dly);
        col->bufferOccupancyBytes[u].push_back(bufOcc);
        col->bufferBasedThroughputMbps[u].push_back(bufThr);
        col->binRxBytes[u] = 0;
        col->binDelaySumMs[u] = 0.0;
        col->binDelayCount[u] = 0;
        col->binActiveTimeS[u] = 0.0;
        col->binBufByteS[u] = 0.0;
    }

    if (nowS + col->intervalS <= simTime + 1e-9)
    {
        Simulator::Schedule(Seconds(col->intervalS), &SampleMetrics, col, simTime);
    }
}

std::string
ToUpper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
    return s;
}

std::string
ResolveOutputPath(const std::string& outputFile)
{
    if (outputFile.find('/') != std::string::npos)
    {
        return outputFile;
    }
    return "scratch/" + outputFile;
}

bool
WriteJsonMetrics(const std::string& path,
                 const std::string& schedulerName,
                 double simTime,
                 const MetricsCollector& col)
{
    std::ofstream out(path);
    if (!out.is_open())
    {
        return false;
    }

    out << std::fixed << std::setprecision(3);
    out << "{\n";
    out << "  \"metadata\": {\n";
    out << "    \"scheduler\": \"" << ToUpper(schedulerName) << "\",\n";
    out << "    \"num_ues\": " << col.numUes << ",\n";
    out << "    \"sim_time_s\": " << simTime << ",\n";
    out << "    \"bw_rb\": " << col.dlBandwidthRb << "\n";
    out << "  },\n";
    out << "  \"summary\": {\n";

    uint64_t sumRxBytes = 0;
    double sumActiveS = 0.0;
    double sumThrMbps = 0.0;
    double sumDelayMs = 0.0;
    size_t delaySamples = 0;
    double sumBufBytes = 0.0;
    size_t bufSamples = 0;
    for (uint32_t u = 0; u < col.numUes; ++u)
    {
        sumRxBytes += col.ueTotalRxBytes[u];
        sumActiveS += col.totalActiveTimeS[u];
        for (size_t i = 0; i < col.throughputMbps[u].size(); ++i)
        {
            if (i < col.delayMs[u].size() && col.delayMs[u][i] > 0.0)
            {
                sumDelayMs += col.delayMs[u][i];
                delaySamples += 1;
            }
            if (i < col.bufferOccupancyBytes[u].size())
            {
                sumBufBytes += col.bufferOccupancyBytes[u][i];
                bufSamples += 1;
            }
        }
    }
    const double activeWinS = std::max(0.001, simTime - col.trafficStartMinS);
    sumThrMbps = (static_cast<double>(sumRxBytes) * 8.0) / (activeWinS * 1e6);
    const double avgDelayMs = delaySamples > 0 ? (sumDelayMs / static_cast<double>(delaySamples)) : 0.0;
    const double avgBufBytes = bufSamples > 0 ? (sumBufBytes / static_cast<double>(bufSamples)) : 0.0;
    double perceivedSum = 0.0;
    uint32_t perceivedCnt = 0;
    for (uint32_t u = 0; u < col.numUes; ++u)
    {
        if (col.totalActiveTimeS[u] > 0.0)
        {
            perceivedSum += (static_cast<double>(col.ueTotalRxBytes[u]) * 8.0) / (col.totalActiveTimeS[u] * 1e6);
            perceivedCnt += 1;
        }
    }
    const double avgPerceivedMbps = perceivedCnt > 0 ? (perceivedSum / static_cast<double>(perceivedCnt)) : 0.0;
    const double totalAvailPrb = activeWinS * 1000.0 * static_cast<double>(col.dlBandwidthRb);
    const double rbUsage = totalAvailPrb > 0.0 ? (static_cast<double>(col.totalAllocatedPrb) / totalAvailPrb) : 0.0;
    const double avgMcs = col.mcsCount > 0 ? (static_cast<double>(col.mcsSum) / static_cast<double>(col.mcsCount)) : 0.0;
    const double tbUsage = col.totalAllocatedPrb > 0 ? (static_cast<double>(sumRxBytes) / static_cast<double>(col.totalAllocatedPrb)) : 0.0;
    const double tbSizePerPrb = col.totalAllocatedPrb > 0 ? (static_cast<double>(col.totalTbBytes) / static_cast<double>(col.totalAllocatedPrb)) : 0.0;

    out << "    \"total_throughput_mbps\": " << sumThrMbps << ",\n";
    out << "    \"avg_delay_ms\": " << avgDelayMs << ",\n";
    out << "    \"avg_buffer_occupancy_bytes\": " << avgBufBytes << ",\n";
    out << "    \"perceived_throughput_mbps\": " << avgPerceivedMbps << ",\n";
    out << "    \"rb_usage\": " << std::setprecision(4) << rbUsage << std::setprecision(3) << ",\n";
    out << "    \"avg_mcs\": " << avgMcs << ",\n";
    out << "    \"tb_usage\": " << tbUsage << ",\n";
    out << "    \"tb_size_per_prb\": " << tbSizePerPrb << ",\n";
    out << "    \"total_allocated_prb\": " << col.totalAllocatedPrb << ",\n";
    out << "    \"total_rx_bytes\": " << sumRxBytes << "\n";
    out << "  },\n";
    out << "  \"metrics\": {\n";

    auto writeMetric = [&](const std::string& name,
                           const std::string& unit,
                           const std::vector<std::vector<double>>& series,
                           bool trailingComma) {
        out << "    \"" << name << "\": {\n";
        out << "      \"unit\": \"" << unit << "\",\n";
        out << "      \"time\": [";
        for (size_t i = 0; i < col.timePoints.size(); ++i)
        {
            out << (i > 0 ? ", " : "") << col.timePoints[i];
        }
        out << "],\n";
        out << "      \"series\": {\n";
        for (uint32_t u = 0; u < col.numUes; ++u)
        {
            out << "        \"UE_" << (u + 1) << "\": [";
            for (size_t i = 0; i < series[u].size(); ++i)
            {
                out << (i > 0 ? ", " : "") << series[u][i];
            }
            out << "]" << (u + 1 < col.numUes ? "," : "") << "\n";
        }
        out << "      }\n";
        out << "    }" << (trailingComma ? "," : "") << "\n";
    };

    writeMetric("throughput", "Mbps", col.throughputMbps, true);
    writeMetric("delay", "ms", col.delayMs, true);
    writeMetric("buffer_occupancy", "bytes", col.bufferOccupancyBytes, true);
    writeMetric("buffer_based_throughput", "Mbps", col.bufferBasedThroughputMbps, false);

    out << "  }\n";
    out << "}\n";
    return true;
}

bool
WriteTxtMetrics(const std::string& path,
                const std::string& schedulerName,
                const MetricsCollector& col)
{
    std::ofstream out(path);
    if (!out.is_open())
    {
        return false;
    }

    out << std::fixed << std::setprecision(3);
    out << "# scheduler: " << ToUpper(schedulerName) << "\n";
    out << "time\tue\tthroughput\tdelay\tbuffer_occupancy\tbuffer_based_throughput\n";
    for (size_t i = 0; i < col.timePoints.size(); ++i)
    {
        for (uint32_t u = 0; u < col.numUes; ++u)
        {
            out << col.timePoints[i] << "\tUE_" << (u + 1) << "\t" << col.throughputMbps[u][i]
                << "\t" << col.delayMs[u][i] << "\t" << col.bufferOccupancyBytes[u][i] << "\t"
                << col.bufferBasedThroughputMbps[u][i] << "\n";
        }
    }
    return true;
}

std::vector<UeTrafficConfig>
LoadTrafficFile(const std::string& path)
{
    std::vector<UeTrafficConfig> list;
    std::ifstream in(path);
    if (!in.is_open())
    {
        return list;
    }

    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::istringstream iss(line);
        UeTrafficConfig cfg;
        if (iss >> cfg.packetSize >> cfg.totalBytes >> cfg.intervalMs >> cfg.startS)
        {
            list.push_back(cfg);
        }
    }
    return list;
}

std::vector<Vector>
LoadPositionsFile(const std::string& path)
{
    std::vector<Vector> positions;
    std::ifstream in(path);
    if (!in.is_open())
    {
        return positions;
    }

    std::string line;
    while (std::getline(in, line))
    {
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::istringstream iss(line);
        double x = 0.0;
        double y = 0.0;
        if (iss >> x >> y)
        {
            positions.emplace_back(x, y, 0.0);
        }
    }
    return positions;
}

std::string
ResolveSchedulerType(const std::string& scheduler)
{
    if (scheduler == "rr")
    {
        return "ns3::RrFfMacScheduler";
    }
    if (scheduler == "pf")
    {
        return "ns3::PfFfMacScheduler";
    }
    if (scheduler == "srpt")
    {
        return "ns3::SrptFfMacScheduler";
    }
    return "";
}

std::string
ResolvePathlossType(const std::string& pathloss)
{
    if (pathloss == "friis")
    {
        return "ns3::FriisPropagationLossModel";
    }
    if (pathloss == "logdistance")
    {
        return "ns3::LogDistancePropagationLossModel";
    }
    if (pathloss == "okumura")
    {
        return "ns3::OkumuraHataPropagationLossModel";
    }
    return "";
}

} // namespace

int
main(int argc, char* argv[])
{
    std::string scheduler = "rr";
    uint16_t numUes = 3;
    double simTime = 5.0;
    std::string outputFile;
    std::string outputFormat = "json";
    std::string trafficFile;
    std::string positionsFile;
    double cellRadius = 100.0;
    double txPowerDbm = 43.0;
    uint16_t dlBandwidth = 25;
    std::string pathloss = "logdistance";
    double ueSpeed = 0.0;
    uint32_t rlcBufferBytes = 0;
    std::string p2pDataRate = "10Gb/s";
    double p2pDelayMs = 10.0;
    bool macTraces = false;
    std::string flowsOutput;

    CommandLine cmd(__FILE__);
    cmd.AddValue("scheduler", "Планировщик (rr, pf, srpt)", scheduler);
    cmd.AddValue("numUes", "Количество абонентов в соте", numUes);
    cmd.AddValue("simTime", "Длительность симуляции (сек)", simTime);
    cmd.AddValue("outputFile", "Имя выходного файла метрик", outputFile);
    cmd.AddValue("outputFormat", "Формат вывода (json, txt)", outputFormat);
    cmd.AddValue("trafficFile", "Файл параметров трафика по UE", trafficFile);
    cmd.AddValue("positionsFile", "Файл координат UE (x y)", positionsFile);
    cmd.AddValue("cellRadius", "Радиус соты (м)", cellRadius);
    cmd.AddValue("txPowerDbm", "Мощность передатчика eNodeB (dBm)", txPowerDbm);
    cmd.AddValue("dlBandwidth", "Ширина полосы в RB (6, 15, 25, 50, 75, 100)", dlBandwidth);
    cmd.AddValue("pathloss", "Модель затухания (friis, logdistance, okumura)", pathloss);
    cmd.AddValue("ueSpeed", "Скорость перемещения UE (м/с)", ueSpeed);
    cmd.AddValue("rlcBufferBytes", "Размер буфера RLC UM в байтах (0 = по умолчанию)", rlcBufferBytes);
    cmd.AddValue("p2pDataRate", "Скорость канала PGW-RemoteHost", p2pDataRate);
    cmd.AddValue("p2pDelayMs", "Задержка канала PGW-RemoteHost (мс)", p2pDelayMs);
    cmd.AddValue("macTraces", "Включить выгрузку DlMacStats.txt (0/1)", macTraces);
    cmd.AddValue("flowsOutput", "Файл CSV со временем завершения потоков (опционально)", flowsOutput);
    cmd.Parse(argc, argv);

    std::vector<UeTrafficConfig> ueTraffic;
    if (!trafficFile.empty())
    {
        ueTraffic = LoadTrafficFile(trafficFile);
        if (ueTraffic.empty())
        {
            std::cerr << "Не удалось прочитать трафик из файла: " << trafficFile << "\n";
            return 1;
        }
        numUes = static_cast<uint16_t>(ueTraffic.size());
    }
    else
    {
        ueTraffic.assign(numUes, UeTrafficConfig{});
    }

    const std::string schedulerType = ResolveSchedulerType(scheduler);
    if (schedulerType.empty())
    {
        std::cerr << "Неизвестный планировщик: " << scheduler << " (ожидалось rr, pf или srpt)\n";
        return 1;
    }

    TypeId schedulerTid;
    if (!TypeId::LookupByNameFailSafe(schedulerType, &schedulerTid))
    {
        std::cerr << "Тип планировщика не зарегистрирован в ns-3: " << schedulerType << "\n";
        return 1;
    }

    const std::string pathlossType = ResolvePathlossType(pathloss);
    if (pathlossType.empty())
    {
        std::cerr << "Неизвестная модель затухания: " << pathloss << "\n";
        return 1;
    }

    Config::SetDefault("ns3::LteEnbPhy::TxPower", DoubleValue(txPowerDbm));
    if (rlcBufferBytes > 0)
    {
        Config::SetDefault("ns3::LteRlcUm::MaxTxBufferSize", UintegerValue(rlcBufferBytes));
    }

    Ptr<LteHelper> lteHelper = CreateObject<LteHelper>();
    Ptr<PointToPointEpcHelper> epcHelper = CreateObject<PointToPointEpcHelper>();
    lteHelper->SetEpcHelper(epcHelper);
    lteHelper->SetSchedulerType(schedulerType);
    lteHelper->SetPathlossModelType(TypeId::LookupByName(pathlossType));
    lteHelper->SetEnbDeviceAttribute("DlBandwidth", UintegerValue(dlBandwidth));
    lteHelper->SetEnbDeviceAttribute("UlBandwidth", UintegerValue(dlBandwidth));

    Ptr<Node> pgw = epcHelper->GetPgwNode();

    NodeContainer remoteHostContainer;
    remoteHostContainer.Create(1);
    Ptr<Node> remoteHost = remoteHostContainer.Get(0);
    InternetStackHelper internet;
    internet.Install(remoteHostContainer);

    PointToPointHelper p2ph;
    p2ph.SetDeviceAttribute("DataRate", DataRateValue(DataRate(p2pDataRate)));
    p2ph.SetDeviceAttribute("Mtu", UintegerValue(1500));
    p2ph.SetChannelAttribute("Delay", TimeValue(MilliSeconds(static_cast<uint64_t>(p2pDelayMs))));
    NetDeviceContainer internetDevices = p2ph.Install(pgw, remoteHost);

    Ipv4AddressHelper ipv4h;
    ipv4h.SetBase("1.0.0.0", "255.0.0.0");
    ipv4h.Assign(internetDevices);

    Ipv4StaticRoutingHelper ipv4RoutingHelper;
    Ptr<Ipv4StaticRouting> remoteHostStaticRouting =
        ipv4RoutingHelper.GetStaticRouting(remoteHost->GetObject<Ipv4>());
    remoteHostStaticRouting->AddNetworkRouteTo(Ipv4Address("7.0.0.0"), Ipv4Mask("255.0.0.0"), 1);

    NodeContainer enbNodes;
    enbNodes.Create(1);
    NodeContainer ueNodes;
    ueNodes.Create(numUes);

    Ptr<ListPositionAllocator> enbPosAlloc = CreateObject<ListPositionAllocator>();
    enbPosAlloc->Add(Vector(0.0, 0.0, 0.0));
    MobilityHelper enbMobility;
    enbMobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    enbMobility.SetPositionAllocator(enbPosAlloc);
    enbMobility.Install(enbNodes);

    std::vector<Vector> fixedPositions;
    if (!positionsFile.empty())
    {
        fixedPositions = LoadPositionsFile(positionsFile);
        if (fixedPositions.empty())
        {
            std::cerr << "Не удалось прочитать координаты из файла: " << positionsFile << "\n";
            return 1;
        }
    }

    Ptr<ListPositionAllocator> uePosAlloc = CreateObject<ListPositionAllocator>();
    Ptr<UniformRandomVariable> randR = CreateObject<UniformRandomVariable>();
    Ptr<UniformRandomVariable> randAngle = CreateObject<UniformRandomVariable>();
    std::vector<double> initDistancesM(numUes, 0.0);
    for (uint32_t u = 0; u < numUes; ++u)
    {
        if (u < fixedPositions.size())
        {
            uePosAlloc->Add(fixedPositions[u]);
            initDistancesM[u] = std::hypot(fixedPositions[u].x, fixedPositions[u].y);
        }
        else
        {
            const double dist = cellRadius * std::sqrt(randR->GetValue(0.0, 1.0));
            const double angle = randAngle->GetValue(0.0, 2.0 * M_PI);
            const double x = dist * std::cos(angle);
            const double y = dist * std::sin(angle);
            uePosAlloc->Add(Vector(x, y, 0.0));
            initDistancesM[u] = dist;
        }
    }

    MobilityHelper ueMobility;
    ueMobility.SetPositionAllocator(uePosAlloc);
    if (ueSpeed > 0.0)
    {
        std::ostringstream speedStr;
        speedStr << "ns3::ConstantRandomVariable[Constant=" << ueSpeed << "]";
        ueMobility.SetMobilityModel("ns3::RandomWalk2dMobilityModel",
                                    "Bounds",
                                    RectangleValue(Rectangle(-cellRadius,
                                                             cellRadius,
                                                             -cellRadius,
                                                             cellRadius)),
                                    "Speed",
                                    StringValue(speedStr.str()));
    }
    else
    {
        ueMobility.SetMobilityModel("ns3::ConstantPositionMobilityModel");
    }
    ueMobility.Install(ueNodes);

    NetDeviceContainer enbLteDevs = lteHelper->InstallEnbDevice(enbNodes);
    NetDeviceContainer ueLteDevs = lteHelper->InstallUeDevice(ueNodes);

    internet.Install(ueNodes);
    Ipv4InterfaceContainer ueIpIface = epcHelper->AssignUeIpv4Address(ueLteDevs);
    for (uint32_t u = 0; u < ueNodes.GetN(); ++u)
    {
        Ptr<Ipv4StaticRouting> ueStaticRouting =
            ipv4RoutingHelper.GetStaticRouting(ueNodes.Get(u)->GetObject<Ipv4>());
        ueStaticRouting->SetDefaultRoute(epcHelper->GetUeDefaultGatewayAddress(), 1);
    }

    lteHelper->Attach(ueLteDevs, enbLteDevs.Get(0));

    MetricsCollector metrics;
    metrics.Init(numUes, 0.1, dlBandwidth);
    double minStart = 1e9;
    for (uint32_t u = 0; u < numUes; ++u)
    {
        metrics.ueDistanceM[u] = initDistancesM[u];
        metrics.ueStartS[u] = ueTraffic[u].startS;
        metrics.ueExpectedBytes[u] = ueTraffic[u].totalBytes;
        minStart = std::min(minStart, ueTraffic[u].startS);
    }
    metrics.trafficStartMinS = (numUes > 0) ? minStart : 0.0;

    Ptr<LteEnbNetDevice> enbDev = DynamicCast<LteEnbNetDevice>(enbLteDevs.Get(0));
    if (enbDev && enbDev->GetMac())
    {
        enbDev->GetMac()->TraceConnectWithoutContext(
            "DlScheduling", MakeBoundCallback(&OnDlScheduling, &metrics));
    }
    if (macTraces)
    {
        lteHelper->EnableMacTraces();
    }

    uint16_t dlPort = 1100;
    ApplicationContainer serverApps;
    for (uint32_t u = 0; u < ueNodes.GetN(); ++u)
    {
        ++dlPort;
        PacketSinkHelper sinkHelper("ns3::UdpSocketFactory",
                                    InetSocketAddress(Ipv4Address::GetAny(), dlPort));
        ApplicationContainer sinkApp = sinkHelper.Install(ueNodes.Get(u));
        serverApps.Add(sinkApp);

        Ptr<PacketSink> sink = DynamicCast<PacketSink>(sinkApp.Get(0));
        sink->TraceConnectWithoutContext("Rx", MakeBoundCallback(&OnRxPacket, &metrics, u));

        const UeTrafficConfig& cfg = ueTraffic[u];
        const uint32_t maxPackets =
            (cfg.totalBytes > 0)
                ? static_cast<uint32_t>((cfg.totalBytes + cfg.packetSize - 1) / cfg.packetSize)
                : 1000000;

        UdpClientHelper dlClient(ueIpIface.GetAddress(u), dlPort);
        dlClient.SetAttribute("Interval", TimeValue(Seconds(cfg.intervalMs / 1000.0)));
        dlClient.SetAttribute("PacketSize", UintegerValue(cfg.packetSize));
        dlClient.SetAttribute("MaxPackets", UintegerValue(maxPackets));

        ApplicationContainer clientApp = dlClient.Install(remoteHost);
        clientApp.Start(Seconds(cfg.startS));
    }

    serverApps.Start(MilliSeconds(100));
    Simulator::Schedule(MilliSeconds(50), &ConnectRlcBufferTraces, &metrics, ueLteDevs);
    Simulator::Schedule(Seconds(0.0), &SampleMetrics, &metrics, simTime);

    Simulator::Stop(Seconds(simTime));
    Simulator::Run();

    std::cout << "Simulation finished: scheduler=" << scheduler << ", numUes=" << numUes
              << ", simTime=" << simTime << "s\n";
    for (uint32_t u = 0; u < serverApps.GetN(); ++u)
    {
        Ptr<PacketSink> sink = DynamicCast<PacketSink>(serverApps.Get(u));
        const uint64_t rxBytes = sink->GetTotalRx();
        const double activeS = metrics.totalActiveTimeS[u];
        const double bbtMbps =
            (activeS > 0.0) ? (static_cast<double>(rxBytes) * 8.0) / (activeS * 1e6) : 0.0;
        std::cout << "  UE_" << (u + 1) << " rxBytes=" << rxBytes
                  << " activeBufTime=" << std::fixed << std::setprecision(4) << activeS
                  << "s bufferBasedThroughput=" << std::setprecision(3) << bbtMbps << " Mbps\n";
    }

    if (!outputFile.empty())
    {
        const std::string outPath = ResolveOutputPath(outputFile);
        bool ok = false;
        if (outputFormat == "txt")
        {
            ok = WriteTxtMetrics(outPath, scheduler, metrics);
        }
        else
        {
            ok = WriteJsonMetrics(outPath, scheduler, simTime, metrics);
        }
        if (!ok)
        {
            std::cerr << "Не удалось записать файл метрик: " << outPath << "\n";
            Simulator::Destroy();
            return 1;
        }
        std::cout << "Saved metrics: " << outPath << "\n";
    }

    if (!flowsOutput.empty())
    {
        const std::string flowsPath = ResolveOutputPath(flowsOutput);
        std::ofstream fout(flowsPath);
        if (!fout.is_open())
        {
            std::cerr << "Не удалось записать flows CSV: " << flowsPath << "\n";
            Simulator::Destroy();
            return 1;
        }
        fout << std::fixed << std::setprecision(4);
        fout << "ue,distance_m,flow_bytes,start_s,first_rx_s,done_s,received_bytes,fct_s\n";
        for (uint32_t u = 0; u < numUes; ++u)
        {
            const double doneS = metrics.ueDoneS[u];
            const double fctS = (doneS >= 0.0) ? (doneS - metrics.ueStartS[u]) : -1.0;
            fout << (u + 1) << ',' << metrics.ueDistanceM[u] << ',' << metrics.ueExpectedBytes[u]
                 << ',' << metrics.ueStartS[u] << ',' << metrics.ueFirstRxS[u] << ',' << doneS
                 << ',' << metrics.ueTotalRxBytes[u] << ',' << fctS << '\n';
        }
        fout.close();
        std::cout << "Saved flows: " << flowsPath << "\n";
    }

    Simulator::Destroy();
    return 0;
}
