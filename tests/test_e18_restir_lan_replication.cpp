#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/core/math.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/ecs/render_scene_bridge.h"
#include "engine/ecs/world.h"
#include "engine/net/reliability.h"
#include "engine/net/replication.h"
#include "engine/net/transport.h"
#include "engine/renderer/scene_preset.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

namespace {

int gFailures = 0;

#define EXPECT_TRUE(cond, msg)                                                                  \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::cerr << "[FAIL] " << (msg) << " (line " << __LINE__ << ")\n";                  \
            ++gFailures;                                                                        \
        } else {                                                                                \
            std::cout << "[PASS] " << (msg) << "\n";                                            \
        }                                                                                       \
    } while (0)

bool ReadbackFrame(rhi::Device& device, renderer::SceneRenderer& sr,
                   rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h, uint64_t& frameIndex,
                   std::vector<uint8_t>& outRgba) {
    rhi::SubmissionToken tok{};
    if (!sr.RenderToTexture(frameIndex++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc, &tok).ok()) {
        return false;
    }
    if (!device.WaitForToken(tok, 5000000000ull).ok()) return false;

    const size_t byteSz = static_cast<size_t>(w) * h * 4u;
    rhi::BufferDesc rb{};
    rb.size = byteSz;
    rb.usage = rhi::BufferUsage::CopyDst;
    rb.memory = rhi::MemoryType::Readback;
    rb.debugName = "E18ReadbackBuf";
    rhi::Handle<rhi::Buffer> rbBuf{};
    if (!device.CreateBuffer(rb, rbBuf).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    rhi::Handle<rhi::CommandList> clH{};
    bool ok = device.CreateCommandList(cld, clH).ok();
    if (ok) {
        rhi::CommandList* cl = device.GetCommandList(clH);
        rhi::ReadbackTicket tk{};
        ok = cl && cl->Begin().ok() &&
             device.GetReadbackManager()
                 ->Enqueue(*cl, {rbBuf, tex, 0, 0, rhi::TextureAspect::All, {w, h, 1}, 0, 0}, &tk)
                 .ok() &&
             cl->End().ok();
        if (ok) {
            rhi::SubmissionToken cpTok{};
            std::array<rhi::CommandList*, 1> sub{cl};
            ok = device.GetQueue(rhi::QueueType::Graphics)
                     ->Submit({sub, {}, "E18Readback"}, &cpTok)
                     .ok() &&
                 device.GetReadbackManager()->Register(cpTok, tk).ok();
            if (ok) {
                std::vector<std::byte> raw(byteSz);
                ok = device.GetReadbackManager()->WaitFor(tk, raw, 5000000000ull).ok();
                (void)device.WaitForToken(cpTok, 5000000000ull);
                if (ok) {
                    outRgba.resize(byteSz);
                    std::memcpy(outRgba.data(), raw.data(), byteSz);
                }
            }
        }
        (void)device.Destroy(clH);
    }
    (void)device.Destroy(rbBuf);
    device.CollectGarbage();
    return ok;
}

double MeanAbsDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); i += 4u) {
        sum += std::abs(int(a[i + 0]) - int(b[i + 0]));
        sum += std::abs(int(a[i + 1]) - int(b[i + 1]));
        sum += std::abs(int(a[i + 2]) - int(b[i + 2]));
    }
    return sum / (static_cast<double>(a.size() / 4u) * 3.0);
}

double MeanLuma(const std::vector<uint8_t>& rgba) {
    if (rgba.empty()) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < rgba.size(); i += 4u) {
        sum += 0.2126 * rgba[i + 0] + 0.7152 * rgba[i + 1] + 0.0722 * rgba[i + 2];
    }
    return sum / static_cast<double>(rgba.size() / 4u);
}

// ============================================================================
// Test 1: Reflection (26 Builtin Components), .scene.json & Preset Round-Trip
// ============================================================================
void TestReflectionAndSerialization() {
    std::cout << "\n--- Test 1: NetworkIdentityComponent Reflection, .scene.json & RESTIR Preset ---\n";
    auto& reg = engine::reflect::ReflectionRegistry::Instance();
    reg.RegisterBuiltinComponents();
    const auto* netInfo = reg.FindComponent("NetworkIdentityComponent");
    EXPECT_TRUE(reg.GetComponents().size() >= 26u && netInfo != nullptr,
                "ReflectionRegistry registers NetworkIdentityComponent (26 builtin components)");

    engine::ecs::World w;
    const auto e = w.CreateEntity("SyncedSailboat");
    auto& ni = w.Emplace<engine::ecs::NetworkIdentityComponent>(e);
    ni.netId = 42u;
    ni.ownerPeerId = 2u;
    ni.replicateRateHz = 30u;
    ni.interpolateRemote = true;
    ni.replicateTransform = true;
    ni.replicateReflected = true;
    ni.archetypeTag = "boat";

    const auto* archFld = reg.FindField(*netInfo, "archetypeTag");
    EXPECT_TRUE(archFld != nullptr, "NetworkIdentityComponent::archetypeTag reflected");
    std::string tagRead;
    EXPECT_TRUE(reg.GetFieldString(&ni, *archFld, tagRead) && tagRead == "boat",
                "Reflection reads NetworkIdentityComponent::archetypeTag");
    EXPECT_TRUE(reg.SetFieldString(&ni, *archFld, "harbor_boat") && ni.archetypeTag == "harbor_boat",
                "Reflection writes NetworkIdentityComponent::archetypeTag");

    const std::string json = w.SerializeSceneJson();
    engine::ecs::World w2;
    std::string err;
    EXPECT_TRUE(w2.DeserializeSceneJson(json, &err), ".scene.json round-trips NetworkIdentityComponent");
    bool matched = false;
    w2.ForEach<engine::ecs::NetworkIdentityComponent>(
        [&](engine::ecs::EntityId, const engine::ecs::NetworkIdentityComponent& rni) {
            matched = (rni.netId == 42u && rni.ownerPeerId == 2u && rni.replicateRateHz == 30u &&
                       rni.interpolateRemote && rni.replicateTransform && rni.replicateReflected &&
                       rni.archetypeTag == "harbor_boat");
        });
    EXPECT_TRUE(matched, "Deserialized NetworkIdentityComponent matches all fields exactly");

    renderer::SceneRendererConfig pCfg{};
    pCfg.enableRestirDi = true;
    pCfg.restirIntensity = 1.45f;
    pCfg.debugView = renderer::DebugViewMode::RestirDi;
    const std::string presetJson = renderer::SerializeRenderPresetJson(pCfg);
    renderer::SceneRendererConfig pLoaded{};
    std::string pErr;
    EXPECT_TRUE(renderer::DeserializeRenderPresetJson(presetJson, pLoaded, &pErr) &&
                    pLoaded.enableRestirDi && std::fabs(pLoaded.restirIntensity - 1.45f) < 1e-3f &&
                    pLoaded.debugView == renderer::DebugViewMode::RestirDi,
                "Render preset JSON round-trips enableRestirDi, restirIntensity & DebugViewMode::RestirDi");
}

// ============================================================================
// Test 2: Real POSIX UDP Socket + 16-bit Seq Wrap + 32-bit ACK Bitmask Recovery
// ============================================================================
void TestUdpTransportAndReliability() {
    std::cout << "\n--- Test 2: POSIX UDP Transport & Dual-Channel ACK Reliability ---\n";

    // 2a. Real non-blocking OS IPv4 UDP loopback exchange
    engine::net::PosixUdpTransport sockA, sockB;
    EXPECT_TRUE(sockA.Bind(0u) && sockB.Bind(0u) && sockA.LocalEndpoint().IsValid() &&
                    sockB.LocalEndpoint().IsValid(),
                "PosixUdpTransport binds two real OS ephemeral IPv4 UDP sockets");
    const char pingMsg[] = "XTENGINE_E18_LAN_PING";
    const int sentN = sockA.SendTo(sockB.LocalEndpoint(), pingMsg, sizeof(pingMsg));
    EXPECT_TRUE(sentN == static_cast<int>(sizeof(pingMsg)), "PosixUdpTransport sends UDP datagram");

    char recvBuf[64]{};
    engine::net::NetEndpoint from{};
    int recvdN = 0;
    for (int i = 0; i < 40 && recvdN <= 0; ++i) {
        recvdN = sockB.RecvFrom(from, recvBuf, sizeof(recvBuf));
    }
    EXPECT_TRUE(recvdN == static_cast<int>(sizeof(pingMsg)) &&
                    std::memcmp(recvBuf, pingMsg, sizeof(pingMsg)) == 0 &&
                    from.port == sockA.LocalEndpoint().port,
                "PosixUdpTransport receives exact UDP datagram & sender port");
    sockA.Close();
    sockB.Close();

    // 2b. 16-bit sequence wrap arithmetic
    EXPECT_TRUE(engine::net::SeqGreater(4u, 65530u) && !engine::net::SeqGreater(65530u, 4u) &&
                    engine::net::SeqDistance(4u, 65530u) == 10u,
                "16-bit RFC-1982 wrap-around sequence arithmetic exact");

    // 2c. Reliable delivery under 15% loss + 60ms jitter + 5% duplication
    engine::net::NetFaultConfig fault{};
    fault.packetLossRate = 0.15f;
    fault.minLatencyMs = 15.0f;
    fault.jitterMs = 60.0f;
    fault.duplicateRate = 0.05f;
    fault.seed = 202618u;
    engine::net::LoopbackNetwork net(fault);
    engine::net::LoopbackTransport tA(net), tB(net);
    EXPECT_TRUE(tA.Bind(9001u) && tB.Bind(9002u), "LoopbackTransport binds virtual endpoints");

    engine::net::PeerConnection connA(tB.LocalEndpoint(), 0.0);
    engine::net::PeerConnection connB(tA.LocalEndpoint(), 0.0);

    constexpr uint32_t kReliableCount = 40u;
    uint32_t receivedMask[2] = {0u, 0u};
    uint32_t uniqueRelRecv = 0u;
    uint32_t dupDeliveries = 0u;
    std::vector<uint8_t> buf(1500u);
    std::vector<uint16_t> acks;

    uint32_t sentRel = 0u;
    const double dt = 1.0 / 60.0;
    for (int tick = 0; tick < 240; ++tick) {
        const double now = tick * dt;
        if (tick < 80 && (tick % 2 == 0) && sentRel < kReliableCount) {
            uint8_t msg[4] = {0xAAu, static_cast<uint8_t>(sentRel), 0x55u, 0x18u};
            connA.SendReliable(tA, msg, sizeof(msg), now);
            ++sentRel;
        }
        if (tick % 3 == 0) {
            uint8_t un[4] = {0x11u, static_cast<uint8_t>(tick & 0xFF), 0u, 0u};
            connA.SendUnreliable(tA, un, sizeof(un), now);
            connB.SendUnreliable(tB, un, sizeof(un), now);
        }
        connA.PumpRetransmits(tA, now);
        connB.PumpRetransmits(tB, now);
        net.AdvanceTime(dt);

        engine::net::NetEndpoint src{};
        for (;;) {
            const int n = tB.RecvFrom(src, buf.data(), buf.size());
            if (n <= 0) break;
            engine::net::PacketHeader hdr{};
            const uint8_t* pl = nullptr;
            size_t plSz = 0u;
            bool deliver = false;
            if (connB.ProcessIncoming(buf.data(), static_cast<size_t>(n), now, hdr, pl, plSz,
                                      deliver, acks) &&
                deliver && hdr.channel == engine::net::NetChannel::Reliable && plSz == 4u &&
                pl[0] == 0xAAu) {
                const uint32_t id = pl[1];
                const uint32_t word = id / 32u;
                const uint32_t bit = id % 32u;
                if ((receivedMask[word] & (1u << bit)) != 0u) {
                    ++dupDeliveries;
                } else {
                    receivedMask[word] |= (1u << bit);
                    ++uniqueRelRecv;
                }
            }
        }
        for (;;) {
            const int n = tA.RecvFrom(src, buf.data(), buf.size());
            if (n <= 0) break;
            engine::net::PacketHeader hdr{};
            const uint8_t* pl = nullptr;
            size_t plSz = 0u;
            bool deliver = false;
            (void)connA.ProcessIncoming(buf.data(), static_cast<size_t>(n), now, hdr, pl, plSz,
                                        deliver, acks);
        }
    }

    std::cout << "  Faulty link: sent=" << net.TotalSentPackets()
              << " dropped=" << net.TotalDroppedPackets()
              << " dup=" << net.TotalDuplicatedPackets()
              << " retransmits=" << connA.Telemetry().packetsRetransmitted
              << " rttMs=" << connA.Telemetry().rttMs << "\n";
    EXPECT_TRUE(uniqueRelRecv == kReliableCount && dupDeliveries == 0u &&
                    connA.PendingReliableCount() == 0u && net.TotalDroppedPackets() > 10u,
                "40/40 reliable packets delivered exactly once with 0 duplicates under 15% loss & 60ms jitter");
}

// ============================================================================
// Test 3: 4-Peer LAN ECS Delta Replication, Prediction, Interpolation & Disconnect
// ============================================================================
void TestFourPeerLanReplication() {
    std::cout << "\n--- Test 3: 4-Peer LAN ECS Delta Replication (15% Loss, 60ms Jitter) ---\n";

    engine::net::NetFaultConfig fault{};
    fault.packetLossRate = 0.15f;
    fault.minLatencyMs = 15.0f;
    fault.jitterMs = 60.0f;
    fault.duplicateRate = 0.04f;
    fault.seed = 20260018u;
    engine::net::LoopbackNetwork lan(fault);

    engine::ecs::World hostWorld, c1World, c2World, c3World;
    engine::net::NetSession host, c1, c2, c3;

    engine::net::NetSessionConfig hostCfg{};
    hostCfg.maxClients = 4u;
    hostCfg.snapshotRateHz = 20.0f;
    hostCfg.peerTimeoutSec = 1.2f;
    hostCfg.localPlayerName = "HarborHost";

    EXPECT_TRUE(host.StartHost(std::make_unique<engine::net::LoopbackTransport>(lan), 7777u, hostCfg),
                "Start LAN Authoritative Host on port 7777");

    // Host spawns a replicated sailboat with LightComponent + ScriptBehaviorComponent
    const auto boat = hostWorld.CreateEntity("HarborSailboat");
    hostWorld.Emplace<engine::ecs::TransformComponent>(boat).SetPosition({4.0f, 0.2f, 6.0f});
    auto& boatLight = hostWorld.Emplace<engine::ecs::LightComponent>(boat);
    boatLight.color[0] = 1.0f;
    boatLight.color[1] = 0.72f;
    boatLight.color[2] = 0.30f;
    boatLight.intensity = 4.5f;
    boatLight.range = 12.0f;
    auto& boatScript = hostWorld.Emplace<engine::ecs::ScriptBehaviorComponent>(boat);
    boatScript.scriptClass = "BoatVoyage";
    boatScript.stateValue = 1.0f;
    const uint32_t boatNetId = host.RegisterReplicatedEntity(hostWorld, boat, 0u, "boat");
    EXPECT_TRUE(boatNetId != 0u, "Host registers replicated Sailboat entity");

    auto startCli = [&](engine::net::NetSession& cli, const char* name, uint16_t port) {
        engine::net::NetSessionConfig cc{};
        cc.localPlayerName = name;
        cc.remoteInterpolationDelaySec = 0.10f;
        return cli.StartClient(std::make_unique<engine::net::LoopbackTransport>(lan),
                               host.GetLocalEndpoint(), port, cc);
    };
    EXPECT_TRUE(startCli(c1, "Sailor_1", 7801u) && startCli(c2, "Sailor_2", 7802u) &&
                    startCli(c3, "Sailor_3", 7803u),
                "Start 3 LAN Clients (4 peers total)");

    constexpr double kDt = 1.0 / 60.0;
    bool c1Moving = true;
    float maxHostTxKbps = 0.0f;
    bool remoteTrajectoryFinite = true;
    double prevBoatXOnC3 = 4.0;
    double maxBoatJumpOnC3 = 0.0;

    // Simulate 240 active gameplay ticks (4.0s) under 15% loss + 60ms jitter
    for (int tick = 0; tick < 240; ++tick) {
        // Host moves the sailboat smoothly & mutates reflected light + script state at tick 90
        if (auto* btr = hostWorld.TryGet<engine::ecs::TransformComponent>(boat)) {
            btr->position.x = 4.0f + static_cast<float>(tick) * 0.04f;
            btr->position.z = 6.0f + std::sin(static_cast<float>(tick) * 0.05f) * 1.5f;
            btr->dirty = true;
        }
        if (tick == 90) {
            if (auto* bl = hostWorld.TryGet<engine::ecs::LightComponent>(boat)) {
                bl->intensity = 11.25f;
                bl->color[0] = 0.25f;
                bl->color[2] = 0.98f;
            }
            if (auto* bs = hostWorld.TryGet<engine::ecs::ScriptBehaviorComponent>(boat)) {
                bs->stateValue = 88.5f;
                bs->stateTag = 7;
            }
        }

        // Clients 1 & 2 actively walk around (Client-Side Prediction + Host Authority)
        if (c1.IsConnected() && tick < 180 && c1Moving) {
            engine::net::PlayerInputCmd in1{};
            in1.moveForward = 1.0f;
            in1.yawRad = 0.45f;
            in1.dt = static_cast<float>(kDt);
            in1.flags = 1u;  // sprint
            c1.SubmitLocalInput(c1World, in1);
        }
        if (c2.IsConnected() && tick < 180) {
            engine::net::PlayerInputCmd in2{};
            in2.moveRight = 1.0f;
            in2.yawRad = -0.30f;
            in2.dt = static_cast<float>(kDt);
            c2.SubmitLocalInput(c2World, in2);
        }

        host.Update(hostWorld, kDt);
        c1.Update(c1World, kDt);
        c2.Update(c2World, kDt);
        c3.Update(c3World, kDt);
        lan.AdvanceTime(kDt);

        maxHostTxKbps = std::max(maxHostTxKbps, host.GetStats().txBytesPerSec / 1024.0f);

        // Verify smooth 100ms interpolated trajectory of Boat on Client 3
        const auto c3Boat = c3.FindEntityByNetId(boatNetId);
        if (c3Boat.IsValid() && c3World.IsAlive(c3Boat) && tick > 50) {
            if (const auto* tr = c3World.TryGet<engine::ecs::TransformComponent>(c3Boat)) {
                if (!std::isfinite(tr->position.x) || !std::isfinite(tr->position.z)) {
                    remoteTrajectoryFinite = false;
                }
                if (tick > 60) {
                    maxBoatJumpOnC3 =
                        std::max(maxBoatJumpOnC3, std::fabs(tr->position.x - prevBoatXOnC3));
                }
                prevBoatXOnC3 = tr->position.x;
            }
        }
    }

    // 75 settle ticks (1.25s) so 100ms interpolation buffer catches up to final static state
    for (int tick = 0; tick < 75; ++tick) {
        host.Update(hostWorld, kDt);
        c1.Update(c1World, kDt);
        c2.Update(c2World, kDt);
        c3.Update(c3World, kDt);
        lan.AdvanceTime(kDt);
    }

    const auto hSt = host.GetStats();
    const auto c1St = c1.GetStats();
    const auto c2St = c2.GetStats();
    const auto c3St = c3.GetStats();
    std::cout << "  4-Peer convergence: hostPeers=" << hSt.connectedPeerCount
              << " entities(H/C1/C2/C3)=" << hSt.replicatedEntityCount << "/"
              << c1St.replicatedEntityCount << "/" << c2St.replicatedEntityCount << "/"
              << c3St.replicatedEntityCount << " peakHostTx=" << maxHostTxKbps
              << " KB/s maxBoatStepC3=" << maxBoatJumpOnC3
              << " m predErrC1=" << c1St.lastPredictionErrorMeters << " m\n";

    EXPECT_TRUE(hSt.connectedPeerCount == 3u && c1.IsConnected() && c2.IsConnected() &&
                    c3.IsConnected(),
                "All 3 clients connected to Authoritative Host under 15% loss & 60ms jitter");
    EXPECT_TRUE(hSt.replicatedEntityCount == 4u && c1St.replicatedEntityCount == 4u &&
                    c2St.replicatedEntityCount == 4u && c3St.replicatedEntityCount == 4u,
                "All 4 peers converge to exact replicated entity count (1 Boat + 3 Avatars)");
    EXPECT_TRUE(remoteTrajectoryFinite && maxBoatJumpOnC3 < 0.65,
                "100ms remote interpolation yields smooth, finite trajectory under 60ms jitter");
    EXPECT_TRUE(maxHostTxKbps < 40.0f,
                "4-peer Host delta snapshot bandwidth strictly within < 40 KB/s budget");

    // Check exact position + reflected Light & Script convergence across all 3 clients!
    const auto* hostBoatTr = hostWorld.TryGet<engine::ecs::TransformComponent>(boat);
    const auto* hostC1Tr =
        hostWorld.TryGet<engine::ecs::TransformComponent>(host.FindEntityByNetId(c1.GetLocalPlayerNetId()));
    auto checkClientBoatAndC1 = [&](const engine::ecs::World& cw, const engine::net::NetSession& cs) {
        const auto cb = cs.FindEntityByNetId(boatNetId);
        if (!cb.IsValid() || !cw.IsAlive(cb)) return false;
        const auto* ctr = cw.TryGet<engine::ecs::TransformComponent>(cb);
        const auto* clt = cw.TryGet<engine::ecs::LightComponent>(cb);
        const auto* csc = cw.TryGet<engine::ecs::ScriptBehaviorComponent>(cb);
        if (!ctr || !clt || !csc || !hostBoatTr) return false;
        const float posErr = engine::Length(ctr->position - hostBoatTr->position);
        const bool reflOk = std::fabs(clt->intensity - 11.25f) < 1e-3f &&
                            std::fabs(clt->color[2] - 0.98f) < 1e-3f &&
                            std::fabs(csc->stateValue - 88.5f) < 1e-3f && csc->stateTag == 7;
        const auto cc1 = cs.FindEntityByNetId(c1.GetLocalPlayerNetId());
        const auto* cc1Tr = cw.TryGet<engine::ecs::TransformComponent>(cc1);
        if (!cc1Tr || !hostC1Tr) return false;
        const float p1Err = engine::Length(cc1Tr->position - hostC1Tr->position);
        return posErr < 0.25f && p1Err < 0.25f && reflOk;
    };
    EXPECT_TRUE(checkClientBoatAndC1(c1World, c1) && checkClientBoatAndC1(c2World, c2) &&
                    checkClientBoatAndC1(c3World, c3),
                "Reflected Light/Script fields & predicted/interpolated positions match across all 4 peers");

    // 3b. Graceful disconnect of Client 3 -> immediate reliable despawn (0 ghosts!)
    c3.Stop(&c3World);
    EXPECT_TRUE(c3World.GetAliveEntityCount() == 0u, "Stopped Client 3 cleans up all local shadow entities");
    for (int tick = 0; tick < 60; ++tick) {
        host.Update(hostWorld, kDt);
        c1.Update(c1World, kDt);
        c2.Update(c2World, kDt);
        lan.AdvanceTime(kDt);
    }
    EXPECT_TRUE(host.GetStats().connectedPeerCount == 2u &&
                    host.GetStats().replicatedEntityCount == 3u &&
                    c1.GetStats().replicatedEntityCount == 3u &&
                    c2.GetStats().replicatedEntityCount == 3u &&
                    hostWorld.GetAliveEntityCount() == 3u && c1World.GetAliveEntityCount() == 3u,
                "Graceful disconnect reliably despawns Client 3 across remaining peers (0 ghost entities)");

    // 3c. Abrupt timeout of Client 2 (stop updating Client 2 without sending Disconnect) -> 0 ghosts!
    for (int tick = 0; tick < 120; ++tick) {
        host.Update(hostWorld, kDt);
        c1.Update(c1World, kDt);
        lan.AdvanceTime(kDt);
    }
    EXPECT_TRUE(host.GetStats().connectedPeerCount == 1u &&
                    host.GetStats().replicatedEntityCount == 2u &&
                    c1.GetStats().replicatedEntityCount == 2u &&
                    hostWorld.GetAliveEntityCount() == 2u && c1World.GetAliveEntityCount() == 2u,
                "Abrupt peer timeout cleanly despawns Client 2 on Host & Client 1 (0 leaks / 0 ghosts)");

    c1.Stop(&c1World);
    c2.Stop(&c2World);
    host.Stop(&hostWorld);
    EXPECT_TRUE(c1World.GetAliveEntityCount() == 0u && hostWorld.GetAliveEntityCount() == 1u,
                "Session shutdown leaves zero leaked peer avatars");
}

// ============================================================================
// Test 4: M28 ReSTIR DI (128 Dynamic Lights) Real Vulkan + Non-RayQuery Fallback
// ============================================================================
void TestVulkanRestirDiAndFallback() {
    std::cout << "\n--- Test 4: M28 ReSTIR DI (128 Lights) & Non-RayQuery Graceful Fallback ---\n";

    std::unique_ptr<rhi::Device> dev;
    rhi::DeviceDesc dd{};
    dd.backend = rhi::BackendType::Vulkan;
    dd.framesInFlight = 2;
    dd.appName = "TestE18_RestirDi";
    bool isVulkan = true;
    if (!rhi::CreateDevice(dd, dev).ok()) {
        isVulkan = false;
        dd.backend = rhi::BackendType::Null;
        EXPECT_TRUE(rhi::CreateDevice(dd, dev).ok(), "Fallback Null Device");
    }
    const bool hasRayQuery = dev->GetCaps().rayQuery;
    std::cout << "[INFO] Backend=" << (isVulkan ? "Vulkan" : "Null")
              << " Device=" << dev->GetAdapterInfo().name
              << " RayQuery=" << (hasRayQuery ? "YES" : "NO (Fallback Clustered)") << "\n";

    // Build night harbor plaza ECS World (ground floor + 8 shadow-casting pillars + back wall + 128 lanterns)
    engine::ecs::World plazaWorld;
    {
        const auto floor = plazaWorld.CreateEntity("PlazaFloor");
        auto& fTr = plazaWorld.Emplace<engine::ecs::TransformComponent>(floor);
        fTr.SetPosition({0.0f, -0.25f, 0.0f});
        fTr.scale = {22.0f, 0.5f, 22.0f};
        auto& fMr = plazaWorld.Emplace<engine::ecs::MeshRendererComponent>(floor);
        fMr.meshId = 0u;
        fMr.materialSlot = 0u;
        fMr.color[0] = 0.72f;
        fMr.color[1] = 0.72f;
        fMr.color[2] = 0.74f;
        fMr.color[3] = 1.0f;

        for (int i = 0; i < 8; ++i) {
            const float ang = static_cast<float>(i) * (6.2831853f / 8.0f);
            const auto pil = plazaWorld.CreateEntity("Pillar_" + std::to_string(i));
            auto& pTr = plazaWorld.Emplace<engine::ecs::TransformComponent>(pil);
            pTr.SetPosition({std::cos(ang) * 4.5f, 1.4f, std::sin(ang) * 4.5f});
            pTr.scale = {0.75f, 2.8f, 0.75f};
            auto& pMr = plazaWorld.Emplace<engine::ecs::MeshRendererComponent>(pil);
            pMr.meshId = 0u;
            pMr.materialSlot = 1u;
            pMr.color[0] = 0.80f;
            pMr.color[1] = 0.78f;
            pMr.color[2] = 0.74f;
            pMr.color[3] = 1.0f;
        }
        const auto wall = plazaWorld.CreateEntity("BackWall");
        auto& wTr = plazaWorld.Emplace<engine::ecs::TransformComponent>(wall);
        wTr.SetPosition({0.0f, 1.5f, -3.5f});
        wTr.scale = {6.0f, 3.0f, 0.5f};
        auto& wMr = plazaWorld.Emplace<engine::ecs::MeshRendererComponent>(wall);
        wMr.meshId = 0u;
        wMr.materialSlot = 0u;
        wMr.color[0] = 0.76f;
        wMr.color[1] = 0.76f;
        wMr.color[2] = 0.78f;
        wMr.color[3] = 1.0f;
    }

    // Build 128 dynamic festive harbor lantern point lights!
    std::vector<renderer::passes::ClusterLightGpu> lights128;
    lights128.reserve(128u);
    for (uint32_t i = 0u; i < 128u; ++i) {
        const uint32_t ring = i % 4u;
        const float ang =
            static_cast<float>(i) * (6.2831853f / 32.0f) + static_cast<float>(ring) * 0.15f;
        const float rad = 2.0f + static_cast<float>(ring) * 2.4f;
        const float px = std::cos(ang) * rad;
        const float pz = std::sin(ang) * rad;
        const float py = 1.15f + 0.35f * static_cast<float>(i % 3u);
        const float cr = (i % 3u == 0u) ? 1.0f : ((i % 3u == 1u) ? 0.25f : 1.0f);
        const float cg = (i % 3u == 0u) ? 0.75f : ((i % 3u == 1u) ? 0.85f : 0.42f);
        const float cb = (i % 3u == 0u) ? 0.30f : ((i % 3u == 1u) ? 1.0f : 0.22f);
        lights128.push_back(renderer::passes::ClusterLightGpu::MakePoint(
            px, py, pz, 7.5f, cr, cg, cb, 7.5f));
    }

    constexpr uint32_t kW = 640u, kH = 360u;
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc;
    td.memory = rhi::MemoryType::GpuOnly;
    rhi::Handle<rhi::Texture> tex{};
    EXPECT_TRUE(dev->CreateTexture(td, tex).ok(), "Create offscreen RGBA8 target (640x360)");

    // Path A: Enable ReSTIR DI (Activates RayQuery ReSTIR on Adreno 840; degrades cleanly on Lavapipe)
    {
        renderer::SceneRendererConfig cfg{};
        cfg.enableDynamicEntityPool = true;
        cfg.dynamicEntityCapacity = 64u;
        cfg.enableBindlessMaterials = true;
        cfg.enableClusteredLighting = true;
        cfg.enableRestirDi = true;
        cfg.restirIntensity = 1.25f;
        cfg.enableRayTracedShadows = true;
        cfg.enableCsmShadows = true;
        cfg.enableLocalLightShadows = true;
        cfg.enableGpuProfiler = true;
        cfg.enableHudOverlay = false;
        cfg.enableAutoExposure = false;
        cfg.enableTaa = false;
        cfg.enableBloom = false;
        cfg.sunElevationDeg = -6.0f;  // Nighttime so 128 lanterns dominate lighting!
        cfg.initialClusterLights = lights128;

        renderer::SceneRenderer sr(*dev, {}, cfg);
        EXPECT_TRUE(sr.Initialize(rhi::Format::RGBA8Unorm).ok(),
                    "Initialize SceneRenderer with enableRestirDi=true & 128 dynamic lights");
        sr.GetCamera().SetPosition(0.0f, 6.2f, 10.5f);
        sr.GetCamera().SetAngles(0.0f, -0.45f);

        engine::ecs::RenderSceneBridge bridge;
        (void)plazaWorld.UpdateTransformHierarchy();
        (void)bridge.Sync(plazaWorld, 1.0f, sr, false, nullptr, nullptr, 1.0f / 60.0f);
        sr.SetClusterLights(lights128);

        uint64_t fIdx = 1u;
        // Warm up 12 frames so ReSTIR DI temporal reservoir converges cleanly (M <= 20)
        for (int i = 0; i < 12; ++i) {
            rhi::SubmissionToken tok{};
            const bool okR =
                sr.RenderToTexture(fIdx++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc, &tok)
                    .ok();
            if (i == 0) {
                EXPECT_TRUE(okR, "Render frame 1 (ReSTIR DI / fallback bootstrap)");
            } else if (!okR) {
                EXPECT_TRUE(false, "Render warmup frame failed");
            }
            (void)dev->WaitForToken(tok, 5000000000ull);
        }
        std::vector<uint8_t> img128;
        EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, img128),
                    "Readback 128-light converged frame");
        const auto st = sr.GetLastFrameStats();

        if (isVulkan && hasRayQuery) {
            EXPECT_TRUE(st.restirDiActive && !st.restirFallbackClustered &&
                            st.restirLightCount == 128u,
                        "RayQuery GPU activates M28 ReSTIR DI with 128 lights");
        } else if (isVulkan && !hasRayQuery) {
            EXPECT_TRUE(!st.restirDiActive && st.restirFallbackClustered &&
                            st.restirLightCount == 128u,
                        "ENG-C-20: Non-RayQuery GPU degrades cleanly to Clustered Forward+ with 0 errors");
        }

        // Compare against zero-light night frame to confirm 128 lanterns actually illuminate scene!
        sr.SetClusterLights({});
        std::vector<uint8_t> imgDark;
        EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, imgDark),
                    "Readback 0-light dark baseline frame");
        sr.SetClusterLights(lights128);
        for (int i = 0; i < 6; ++i) {
            rhi::SubmissionToken tok{};
            (void)sr.RenderToTexture(fIdx++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc, &tok);
            (void)dev->WaitForToken(tok, 5000000000ull);
        }

        const double luma128 = MeanLuma(img128);
        const double lumaDark = MeanLuma(imgDark);
        const double lightDiff = MeanAbsDiff(img128, imgDark);
        std::cout << "  128-light luma=" << luma128 << " vs dark=" << lumaDark
                  << " diff=" << lightDiff << "\n";
        if (isVulkan) {
            EXPECT_TRUE(luma128 > lumaDark + 4.0 && lightDiff > 4.0,
                        "128 dynamic lanterns illuminate night plaza cleanly");
        }

        // 24th Debug View: DebugViewMode::RestirDi (#24 RESTIR)
        if (isVulkan && hasRayQuery) {
            sr.SetDebugViewMode(renderer::DebugViewMode::RestirDi);
            std::vector<uint8_t> imgRestirDiag;
            EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, imgRestirDiag),
                        "Render DebugViewMode::RestirDi (#24 RESTIR diagnostic view)");
            const double diagDiff = MeanAbsDiff(img128, imgRestirDiag);
            std::cout << "  DebugViewMode::RestirDi (#24 RESTIR) diff=" << diagDiff << "\n";
            EXPECT_TRUE(diagDiff > 6.0, "DebugViewMode::RestirDi produces vivid reservoir heatmap");
            sr.SetDebugViewMode(renderer::DebugViewMode::Final);

            // Resize zero-WaitIdle verification + 1280x720 GPU timing benchmark (< 2.2 ms budget!)
            constexpr uint32_t kPerfW = 1280u, kPerfH = 720u;
            rhi::TextureDesc ptd = td;
            ptd.extent = {kPerfW, kPerfH, 1u};
            rhi::Handle<rhi::Texture> perfTex{};
            EXPECT_TRUE(dev->CreateTexture(ptd, perfTex).ok(),
                        "Create 1280x720 target for M28 perf check");
            sr.OnResize(kPerfW, kPerfH);
            double bestRestirMs = 1e9;
            for (int i = 0; i < 10; ++i) {
                rhi::SubmissionToken tok{};
                const bool okP = sr.RenderToTexture(fIdx++, 1.0f / 60.0f, perfTex,
                                                    rhi::ResourceState::CopySrc, &tok)
                                     .ok();
                if (i == 0) {
                    EXPECT_TRUE(okP, "Dynamic resize to 1280x720 zero-WaitIdle OK");
                } else if (!okP) {
                    EXPECT_TRUE(false, "1280x720 perf frame failed");
                }
                (void)dev->WaitForToken(tok, 5000000000ull);
                const auto& snap = sr.GetLastGpuProfile();
                if (snap.valid) {
                    double rSum = 0.0;
                    for (const auto& p : snap.passes) {
                        if (p.name == "RestirInitialPass" ||
                            p.name == "RestirTemporalSpatialPass" ||
                            p.name == "RestirResolvePass") {
                            rSum += p.durationMs;
                        }
                    }
                    if (rSum > 0.0) bestRestirMs = std::min(bestRestirMs, rSum);
                }
            }
            if (bestRestirMs < 1e8) {
                const bool isHardwareGpu =
                    isVulkan && (dev->GetAdapterInfo().type != rhi::AdapterType::Software);
                std::cout << "  [PERF] M28 ReSTIR DI (1280x720, 128 lights) GPU=" << bestRestirMs
                          << " ms" << (isHardwareGpu ? " (hardware budget < 2.2 ms)" : " (software CPU)")
                          << "\n";
                if (isHardwareGpu) {
                    EXPECT_TRUE(bestRestirMs < 2.2,
                                "M28 ReSTIR DI 128-light hardware GPU pass time within < 2.2 ms budget");
                } else {
                    EXPECT_TRUE(bestRestirMs > 0.0,
                                "M28 ReSTIR DI software Vulkan pass timing valid");
                }
            }
            (void)dev->Destroy(perfTex);
        }

        // Runtime toggle ReSTIR DI off -> seamless fallback to Clustered Forward+ with 0 errors
        if (isVulkan && hasRayQuery) {
            EXPECT_TRUE(sr.SetRestirDiEnabled(false),
                        "Runtime toggle ReSTIR DI -> Clustered fallback");
            std::vector<uint8_t> imgFallback;
            EXPECT_TRUE(ReadbackFrame(*dev, sr, tex, kW, kH, fIdx, imgFallback),
                        "Render Clustered Forward+ fallback after disabling ReSTIR DI");
            EXPECT_TRUE(!sr.GetLastFrameStats().restirDiActive &&
                            MeanLuma(imgFallback) > lumaDark + 4.0,
                        "Clustered Forward+ fallback cleanly illuminates all 128 lights");
        }

        bridge.Reset(&sr, nullptr);
        sr.ShutdownResources();
    }

    // Path B (ENG-C-20): Explicit non-RayQuery graceful degradation (preferCsmOverRayQuery + enableRestirDi)
    if (isVulkan) {
        renderer::SceneRendererConfig fbCfg{};
        fbCfg.enableDynamicEntityPool = true;
        fbCfg.dynamicEntityCapacity = 64u;
        fbCfg.enableBindlessMaterials = true;
        fbCfg.enableClusteredLighting = true;
        fbCfg.enableRestirDi = true;
        fbCfg.enableCsmShadows = true;
        fbCfg.preferCsmOverRayQuery = true;  // Forces non-RayQuery Clustered + Shadow Atlas fallback
        fbCfg.enableLocalLightShadows = true;
        fbCfg.preferLocalShadowAtlas = true;
        fbCfg.enableHudOverlay = false;
        fbCfg.enableAutoExposure = false;
        fbCfg.enableTaa = false;
        fbCfg.enableBloom = false;
        fbCfg.sunElevationDeg = -6.0f;
        fbCfg.initialClusterLights = lights128;

        renderer::SceneRenderer srFb(*dev, {}, fbCfg);
        EXPECT_TRUE(srFb.Initialize(rhi::Format::RGBA8Unorm).ok(),
                    "ENG-C-20: Initialize non-RayQuery fallback renderer with enableRestirDi=true");
        srFb.GetCamera().SetPosition(0.0f, 6.2f, 10.5f);
        srFb.GetCamera().SetAngles(0.0f, -0.45f);
        engine::ecs::RenderSceneBridge fbBridge;
        (void)plazaWorld.UpdateTransformHierarchy();
        (void)fbBridge.Sync(plazaWorld, 1.0f, srFb, false, nullptr, nullptr, 1.0f / 60.0f);
        srFb.SetClusterLights(lights128);

        uint64_t fIdx = 1u;
        std::vector<uint8_t> imgFb;
        EXPECT_TRUE(ReadbackFrame(*dev, srFb, tex, kW, kH, fIdx, imgFb),
                    "ENG-C-20: Render non-RayQuery Clustered + Shadow Atlas fallback cleanly");
        const auto fbSt = srFb.GetLastFrameStats();
        EXPECT_TRUE(!fbSt.restirDiActive && fbSt.restirFallbackClustered &&
                        fbSt.restirLightCount == 128u,
                    "ENG-C-20: Fallback reports restirDiActive=false & restirFallbackClustered=true with 0 errors");
        fbBridge.Reset(&srFb, nullptr);
        srFb.ShutdownResources();
    }

    (void)dev->Destroy(tex);
    (void)dev->Shutdown();
}

}  // namespace

int main() {
    std::cout << "=== XTEngine E18 / M28 Test Suite (T-21 / ENG-C-20): ReSTIR DI & LAN ECS Replication ===\n";
    TestReflectionAndSerialization();
    TestUdpTransportAndReliability();
    TestFourPeerLanReplication();
    TestVulkanRestirDiAndFallback();

    if (gFailures == 0) {
        std::cout << "\nALL E18 / M28 (T-21 / ENG-C-20) TESTS PASSED!\n";
        return 0;
    }
    std::cerr << "\nE18 / M28 TESTS FAILED: " << gFailures << " failure(s)\n";
    return 1;
}
