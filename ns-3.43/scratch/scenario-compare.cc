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
    std::map<uint16_t, uint32_t> rntiToUe;

    void Init(uint32_t n, double interval)
    {
        numUes = n;
        intervalS = interval;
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
    }
};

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
    col->binRxBytes[ueIdx] += packet->GetSize();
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
    out << "    \"sim_time_s\": " << simTime << "\n";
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
    p2ph.SetDeviceAttribute("DataRate", DataRateValue(DataRate("10Gb/s")));
    p2ph.SetDeviceAttribute("Mtu", UintegerValue(1500));
    p2ph.SetChannelAttribute("Delay", TimeValue(MilliSeconds(10)));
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
    for (uint32_t u = 0; u < numUes; ++u)
    {
        if (u < fixedPositions.size())
        {
            uePosAlloc->Add(fixedPositions[u]);
        }
        else
        {
            const double dist = cellRadius * std::sqrt(randR->GetValue(0.0, 1.0));
            const double angle = randAngle->GetValue(0.0, 2.0 * M_PI);
            uePosAlloc->Add(Vector(dist * std::cos(angle), dist * std::sin(angle), 0.0));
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
    metrics.Init(numUes, 0.1);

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

    Simulator::Destroy();
    return 0;
}
