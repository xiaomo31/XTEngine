#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "engine/animation/animation_system.h"
#include "engine/animation/blend_tree.h"
#include "engine/animation/ik_solver.h"
#include "engine/animation/pose.h"
#include "engine/animation/procedural_humanoid.h"
#include "engine/core/event_bus.h"
#include "engine/core/math.h"
#include "engine/ecs/components.h"
#include "engine/ecs/world.h"
#include "engine/physics/physics_world.h"
#include "engine/renderer/assets/gltf_loader.h"
#include "engine/renderer/scene_renderer.h"
#include "engine/rhi/core/rhi.h"

using namespace engine;
using namespace engine::animation;
using namespace engine::ecs;
using namespace engine::physics;

#define CHECK(cond, msg)                                                                     \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << " — " << (msg) << "\n"; \
            return false;                                                                    \
        }                                                                                    \
    } while (0)

namespace {

float QuatAbsDot(const Quat& a, const Quat& b) noexcept {
    return std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
}

bool TestBlendTree1DAnd2D() {
    Skeleton skel;
    skel.BuildHumanoidBiped();

    std::vector<AnimationClip> clips;
    clips.push_back(MakeHumanoidIdleClip());  // 0
    clips.push_back(MakeHumanoidWalkClip());  // 1
    clips.push_back(MakeHumanoidRunClip());   // 2
    clips.push_back(MakeHumanoidJumpClip());  // 3
    clips.push_back(MakeHumanoidSwimClip());  // 4

    // 1. 1D BlendTree (Idle 0.0 -> Walk 3.2 -> Run 6.8)
    BlendTree1D tree1D;
    tree1D.AddSample(0.0f, 0u, 1.0f);
    tree1D.AddSample(3.2f, 1u, 1.0f);
    tree1D.AddSample(6.8f, 2u, 1.15f);

    LocalPose pIdleRef, pWalkRef, pRunRef, pAt0, pAtMid, pAtWalk, pAtRun;
    clips[0].SamplePose(skel, 0.25f * clips[0].duration, pIdleRef);
    clips[1].SamplePose(skel, 0.25f * clips[1].duration, pWalkRef);
    clips[2].SamplePose(skel, 0.25f * clips[2].duration, pRunRef);

    uint32_t domClip = 99u;
    float alpha = -1.0f;
    const float durIdle = tree1D.Evaluate(skel, clips, 0.0f, 0.25f, pAt0, &domClip, &alpha);
    CHECK(domClip == 0u && alpha == 0.0f, "1D tree at 0.0 should select Idle");
    CHECK(QuatAbsDot(pAt0.joints[kBoneThighL].rotation, pIdleRef.joints[kBoneThighL].rotation) >
              0.9999f,
          "1D tree at 0.0 must match Idle pose exactly");

    const float durMid = tree1D.Evaluate(skel, clips, 1.6f, 0.25f, pAtMid, &domClip, &alpha);
    CHECK(std::fabs(alpha - 0.5f) < 1e-4f, "1D tree midpoint alpha should be 0.5");
    CHECK(durMid < durIdle, "1D tree effective duration should speed up toward Walk");

    // Verify ThighL angle at speed=1.6 lies strictly between Idle and Walk!
    const float dotIdleWalk =
        QuatAbsDot(pIdleRef.joints[kBoneThighL].rotation, pWalkRef.joints[kBoneThighL].rotation);
    const float dotMidIdle =
        QuatAbsDot(pAtMid.joints[kBoneThighL].rotation, pIdleRef.joints[kBoneThighL].rotation);
    const float dotMidWalk =
        QuatAbsDot(pAtMid.joints[kBoneThighL].rotation, pWalkRef.joints[kBoneThighL].rotation);
    CHECK(dotMidIdle > dotIdleWalk && dotMidWalk > dotIdleWalk,
          "Midpoint blend rotation must lie smoothly between Idle and Walk");

    const float durWalk = tree1D.Evaluate(skel, clips, 3.2f, 0.25f, pAtWalk);
    const float durRun = tree1D.Evaluate(skel, clips, 6.8f, 0.25f, pAtRun);
    CHECK(durRun < durWalk, "Run duration should be faster than Walk");
    CHECK(QuatAbsDot(pAtRun.joints[kBoneThighL].rotation, pRunRef.joints[kBoneThighL].rotation) >
              0.9999f,
          "1D tree at 6.8 must match Run pose exactly");

    // 2. 2D Freeform BlendTree (5-point directional star)
    BlendTree2D tree2D;
    tree2D.AddSample(0.0f, 0.0f, 0u);   // Center Idle
    tree2D.AddSample(0.0f, 1.0f, 1u);   // Forward Walk
    tree2D.AddSample(0.0f, -1.0f, 2u);  // Back
    tree2D.AddSample(-1.0f, 0.0f, 3u);  // Strafe L
    tree2D.AddSample(1.0f, 0.0f, 4u);   // Strafe R

    std::vector<float> w;
    tree2D.ComputeWeights(0.0f, 1.0f, w);
    CHECK(std::fabs(w[1] - 1.0f) < 1e-5f, "2D tree exact sample point must yield weight 1.0");

    for (float gy = -1.2f; gy <= 1.21f; gy += 0.6f) {
        for (float gx = -1.2f; gx <= 1.21f; gx += 0.6f) {
            tree2D.ComputeWeights(gx, gy, w);
            float sum = 0.0f;
            for (float wi : w) {
                CHECK(wi >= -1e-5f && wi <= 1.0001f, "2D weight out of [0..1]");
                sum += wi;
            }
            CHECK(std::fabs(sum - 1.0f) < 1e-4f, "2D weights must sum to 1.0");
            LocalPose p2d;
            (void)tree2D.Evaluate(skel, clips, gx, gy, 0.3f, p2d);
            CHECK(p2d.Size() == skel.GetBoneCount(), "2D blended pose size mismatch");
            const Quat& q = p2d.joints[kBoneSpine].rotation;
            const float qLen = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            CHECK(std::fabs(qLen - 1.0f) < 1e-3f, "2D blended quaternion must be unit length");
        }
    }

    std::cout << "[PASS] TestBlendTree1DAnd2D (1D Idle/Walk/Run phase-sync + 2D 5-pt Johansen weights)\n";
    return true;
}

bool TestFsmCrossFadeMasksAndEvents() {
    Skeleton skel;
    skel.BuildHumanoidBiped();

    AnimationStateMachine fsm;
    const auto h = SetupHumanoidLocomotionFsm(skel, fsm);

    LocalPose pose;
    // 1. Run 2 full Walk cycles & count FootstepL / FootstepR events
    fsm.SetFloat("speed", 3.2f);
    fsm.SetBool("grounded", true);
    fsm.SetBool("swimming", false);

    uint32_t footLCount = 0u;
    uint32_t footRCount = 0u;
    constexpr float kDt = 1.0f / 60.0f;
    for (int i = 0; i < 120; ++i) {  // 2.0s (~2.27 walk cycles)
        fsm.Update(skel, kDt, pose);
        for (const auto& ev : fsm.GetLastTriggeredEvents()) {
            if (ev.eventName == "FootstepL") ++footLCount;
            if (ev.eventName == "FootstepR") ++footRCount;
        }
    }
    CHECK(footLCount >= 2u && footRCount >= 2u,
          "Walk cycle should fire FootstepL and FootstepR events deterministically");

    // 2. Smooth Cross-Fade transition: Locomotion -> Jump
    fsm.SetBool("grounded", false);
    fsm.Update(skel, kDt, pose);
    CHECK(fsm.GetCurrentStateIndex() == h.stateJump, "FSM should transition to Jump");
    CHECK(fsm.IsTransitioning(), "Jump transition should begin smooth cross-fade");
    float prevAlpha = fsm.GetTransitionAlpha();
    CHECK(prevAlpha > 0.0f && prevAlpha < 0.5f, "Initial cross-fade alpha should be small");

    for (int i = 0; i < 12; ++i) {
        fsm.Update(skel, kDt, pose);
        const float curAlpha = fsm.GetTransitionAlpha();
        CHECK(curAlpha >= prevAlpha - 1e-5f, "Cross-fade alpha must advance monotonically");
        prevAlpha = curAlpha;
    }
    CHECK(!fsm.IsTransitioning() && prevAlpha >= 0.999f,
          "Cross-fade should finish cleanly after transition duration");

    // 3. Layered Upper-Body BoneMask isolation check
    fsm.SetBool("grounded", true);
    for (int i = 0; i < 20; ++i) fsm.Update(skel, kDt, pose);

    // Clone identical FSM with Wave overlay active vs inactive
    AnimationStateMachine fsmBase = fsm;
    AnimationStateMachine fsmMasked = fsm;
    fsmMasked.SetOverlayLayerTargetWeight(h.layerUpperWave, 1.0f);

    LocalPose pBase, pMasked;
    uint32_t waveApexCount = 0u;
    for (int i = 0; i < 45; ++i) {
        fsmBase.Update(skel, kDt, pBase);
        fsmMasked.Update(skel, kDt, pMasked);
        for (const auto& ev : fsmMasked.GetLastTriggeredEvents()) {
            if (ev.eventName == "WaveApex") ++waveApexCount;
        }
    }

    // Legs MUST remain 100% untouched by the Chest-subtree upper-body mask!
    const float legLDot =
        QuatAbsDot(pBase.joints[kBoneThighL].rotation, pMasked.joints[kBoneThighL].rotation);
    const float legRDot =
        QuatAbsDot(pBase.joints[kBoneShinR].rotation, pMasked.joints[kBoneShinR].rotation);
    const float armRDot =
        QuatAbsDot(pBase.joints[kBoneUpperArmR].rotation, pMasked.joints[kBoneUpperArmR].rotation);

    CHECK(legLDot > 0.99999f && legRDot > 0.99999f,
          "Upper-body BoneMask must NOT leak onto lower-body leg bones");
    CHECK(armRDot < 0.85f, "Upper-body Wave overlay must visibly animate masked right arm");
    CHECK(waveApexCount >= 1u, "Overlay layer should fire WaveApex event");

    std::cout << "[PASS] TestFsmCrossFadeMasksAndEvents (events L=" << footLCount
              << "/R=" << footRCount << "/Wave=" << waveApexCount
              << ", legIsolationDot=" << legLDot << ", armWaveDot=" << armRDot << ")\n";
    return true;
}

bool TestAnalyticalTwoBoneAndLookAtIkAccuracy() {
    Skeleton skel;
    skel.BuildHumanoidBiped();

    // 1. Verify exact 2-Bone IK reach accuracy (< 1mm) & bone-length preservation across 6 targets
    const Vec3 targets[6] = {
        {-0.14f, -0.58f, 0.16f},   // Stepped up & forward
        {-0.14f, -0.46f, 0.05f},   // High stair step
        {-0.22f, -0.66f, -0.10f},  // Slightly back & out
        {-0.14f, -0.74f, 0.00f},   // Near full extension
        {-0.08f, -0.52f, 0.24f},   // Stride lift
        {-0.18f, -0.35f, 0.18f},   // Deep crouch bend
    };

    float maxResidual = 0.0f;
    for (int i = 0; i < 6; ++i) {
        LocalPose pose;
        pose.SetFromBindPose(skel);

        std::vector<Mat4> preG, postG;
        skel.ComputeGlobalMatrices(pose, preG);
        const float origL1 =
            Length(preG[kBoneShinL].ExtractTranslation() - preG[kBoneThighL].ExtractTranslation());
        const float origL2 =
            Length(preG[kBoneFootL].ExtractTranslation() - preG[kBoneShinL].ExtractTranslation());

        TwoBoneIkRequest req{};
        req.rootBone = kBoneThighL;
        req.midBone = kBoneShinL;
        req.tipBone = kBoneFootL;
        req.targetModelSpace = targets[i];
        req.poleModelSpace = {-0.14f, -0.35f, 1.0f};  // Knee bends strictly forward (+Z)
        req.weight = 1.0f;

        const TwoBoneIkResult res = SolveTwoBoneIk(skel, pose, req);
        CHECK(res.solved, "2-Bone IK should solve reachable leg target");
        CHECK(res.residualError < 0.001f, "2-Bone IK tip residual error exceeded 1 mm");
        maxResidual = std::max(maxResidual, res.residualError);

        skel.ComputeGlobalMatrices(pose, postG);
        const Vec3 pRoot = postG[kBoneThighL].ExtractTranslation();
        const Vec3 pKnee = postG[kBoneShinL].ExtractTranslation();
        const Vec3 pFoot = postG[kBoneFootL].ExtractTranslation();
        const float newL1 = Length(pKnee - pRoot);
        const float newL2 = Length(pFoot - pKnee);
        CHECK(std::fabs(newL1 - origL1) < 1e-4f && std::fabs(newL2 - origL2) < 1e-4f,
              "2-Bone IK must strictly preserve upper & lower bone lengths");
        // Verify knee points forward (+Z side of root->foot line)
        const float midLineZ = 0.5f * (pRoot.z + pFoot.z);
        CHECK(pKnee.z >= midLineZ - 1e-3f, "Knee bent backward instead of toward +Z pole vector");
    }

    // 2. Verify Head LookAt IK alignment + anatomical yaw clamping
    {
        LocalPose pose;
        pose.SetFromBindPose(skel);
        std::vector<Mat4> g;
        skel.ComputeGlobalMatrices(pose, g);
        const Vec3 headPos = g[kBoneHead].ExtractTranslation();

        // 40 deg right, slightly up -> inside clamp range
        const Vec3 target{headPos.x + 2.0f, headPos.y + 0.5f, headPos.z + 2.4f};
        CHECK(SolveLookAtIk(skel, pose,
                            {kBoneHead, target, {0.0f, 0.0f, 1.0f}, 68.0f, 38.0f, 1.0f}),
              "LookAt IK solve failed");
        skel.ComputeGlobalMatrices(pose, g);
        const Quat headRot = ExtractRotationFromMat4(g[kBoneHead]);
        const Vec3 headFwd = Normalize(Quat::RotateVec(headRot, {0.0f, 0.0f, 1.0f}));
        const Vec3 wantDir = Normalize(target - headPos);
        CHECK(Dot(headFwd, wantDir) > 0.999f, "Head LookAt should align within < 2.5 deg");

        // Extreme target directly behind (-Z) -> must clamp to maxYawDeg (68 deg)
        pose.SetFromBindPose(skel);
        const Vec3 behindTarget{headPos.x + 0.2f, headPos.y, headPos.z - 5.0f};
        CHECK(SolveLookAtIk(skel, pose,
                            {kBoneHead, behindTarget, {0.0f, 0.0f, 1.0f}, 68.0f, 38.0f, 1.0f}),
              "LookAt clamped solve failed");
        skel.ComputeGlobalMatrices(pose, g);
        const Vec3 clampedFwd =
            Normalize(Quat::RotateVec(ExtractRotationFromMat4(g[kBoneHead]), {0.0f, 0.0f, 1.0f}));
        // cos(68 deg) = 0.3746 -> clamped forward Z must stay >= 0.35 (never snaps 180 deg backward!)
        CHECK(clampedFwd.z > 0.34f, "Head LookAt failed to clamp anatomical maxYawDeg");
    }

    std::cout << "[PASS] TestAnalyticalTwoBoneAndLookAtIkAccuracy (6 targets maxResidual="
              << (maxResidual * 1000.0f) << " mm < 1.0 mm, knee pole + LookAt clamp verified)\n";
    return true;
}

bool TestPhysicsFootPlacementOnStairsAndJsonRoundTrip() {
    World world;
    PhysicsWorld phys;
    phys.SetOceanWaterLevel(-50.0f);

    // Flat floor y <= 0.0
    const EntityId floor = world.CreateEntity("Floor");
    world.Emplace<TransformComponent>(floor).SetPosition({0.0f, -0.5f, 0.0f});
    auto& fCol = world.Emplace<ColliderComponent>(floor);
    fCol.shape = ColliderShape::Box;
    fCol.halfExtents = {10.0f, 0.5f, 10.0f};

    // Stair step on +X side (x in [0.02, 2.02], top y = 0.24m)
    const EntityId step = world.CreateEntity("StairStep");
    world.Emplace<TransformComponent>(step).SetPosition({1.02f, 0.12f, 0.0f});
    auto& sCol = world.Emplace<ColliderComponent>(step);
    sCol.shape = ColliderShape::Box;
    sCol.halfExtents = {1.0f, 0.12f, 2.0f};

    // Character straddling the step: Left foot at x = -0.14 (floor y=0.0), Right foot at x = +0.14 (step y=0.24)
    const EntityId ch = world.CreateEntity("StairWalker");
    auto& cTr = world.Emplace<TransformComponent>(ch);
    cTr.SetPosition({0.0f, 0.80f, 0.0f});
    auto& anim = world.Emplace<AnimatorComponent>(ch);
    anim.driveFromKcc = false;
    anim.speedParam = 0.0f;
    anim.enableFootIk = true;
    anim.footIkWeight = 1.0f;
    anim.enableLookAtIk = true;
    anim.lookAtTarget = {0.0f, 1.5f, 5.0f};

    const EntityId footLVis = world.CreateEntity("FootLVis");
    world.Emplace<BoneAttachmentComponent>(footLVis).boneName = "FootL";
    world.SetParent(footLVis, ch);

    const EntityId footRVis = world.CreateEntity("FootRVis");
    world.Emplace<BoneAttachmentComponent>(footRVis).boneName = "FootR";
    world.SetParent(footRVis, ch);

    // ENG-C-10: Verify lossless .scene.json round-trip of AnimatorComponent & BoneAttachmentComponent
    const std::string j1 = world.SerializeSceneJson();
    World wCopy;
    std::string err;
    CHECK(wCopy.DeserializeSceneJson(j1, &err), "Animator JSON deserialize failed");
    const std::string j2 = wCopy.SerializeSceneJson();
    CHECK(j1 == j2, "E5 Animator/BoneAttachment .scene.json round-trip mismatch (ENG-C-10)");

    phys.SyncBroadphase(world);
    AnimationSystem animSys;
    EventBus bus;
    animSys.Update(world, 1.0f / 60.0f, &phys, &bus);

    const Vec3 footLWorld = world.TryGet<TransformComponent>(footLVis)->worldMatrix.ExtractTranslation();
    const Vec3 footRWorld = world.TryGet<TransformComponent>(footRVis)->worldMatrix.ExtractTranslation();
    const float heightDiff = footRWorld.y - footLWorld.y;

    CHECK(std::fabs(footLWorld.y - 0.04f) < 0.03f, "Left foot should plant cleanly on floor y=0.04");
    CHECK(std::fabs(footRWorld.y - 0.28f) < 0.03f, "Right foot should plant cleanly on 0.24m stair y=0.28");
    CHECK(std::fabs(heightDiff - 0.24f) < 0.03f, "Foot IK stair elevation delta mismatch");

    std::cout << "[PASS] TestPhysicsFootPlacementOnStairsAndJsonRoundTrip (FootL.y="
              << footLWorld.y << "m, FootR.y=" << footRWorld.y
              << "m, stairDelta=" << heightDiff << "m, JSON 100% lossless)\n";
    return true;
}

bool RenderAndReadbackRgba8(rhi::Device& device, renderer::SceneRenderer& sr,
                            rhi::Handle<rhi::Texture> tex, uint32_t w, uint32_t h,
                            uint64_t& frameIndex, std::vector<uint8_t>& outRgba) {
    rhi::SubmissionToken tok{};
    if (!sr.RenderToTexture(frameIndex++, 1.0f / 60.0f, tex, rhi::ResourceState::CopySrc, &tok)
             .ok()) {
        return false;
    }
    if (tok.IsValid()) {
        (void)device.WaitForToken(tok, 5000000000ull);
    }

    const uint64_t byteCount = static_cast<uint64_t>(w) * h * 4ull;
    rhi::BufferDesc sbDesc{};
    sbDesc.size = byteCount;
    sbDesc.usage = rhi::BufferUsage::CopyDst;
    sbDesc.memory = rhi::MemoryType::Readback;
    rhi::Handle<rhi::Buffer> staging{};
    if (!device.CreateBuffer(sbDesc, staging).ok()) return false;

    rhi::CommandListDesc cld{};
    cld.queueType = rhi::QueueType::Graphics;
    cld.debugName = "E5ReadbackCL";
    rhi::Handle<rhi::CommandList> clH{};
    if (!device.CreateCommandList(cld, clH).ok()) {
        (void)device.Destroy(staging);
        return false;
    }
    rhi::CommandList* cl = device.GetCommandList(clH);
    if (!cl || !cl->Begin().ok()) {
        (void)device.Destroy(clH);
        (void)device.Destroy(staging);
        return false;
    }
    rhi::ReadbackDesc rd{};
    rd.stagingBuffer = staging;
    rd.texture = tex;
    rd.aspect = rhi::TextureAspect::All;
    rd.extent = {w, h, 1u};
    rhi::ReadbackTicket ticket{};
    const bool enqOk = device.GetReadbackManager()->Enqueue(*cl, rd, &ticket).ok();
    const bool endOk = cl->End().ok();
    std::array<rhi::CommandList*, 1> lists{cl};
    rhi::SubmitDesc sd{};
    sd.commandLists = lists;
    rhi::SubmissionToken copyTok{};
    const bool subOk =
        enqOk && endOk && device.GetQueue(rhi::QueueType::Graphics)->Submit(sd, &copyTok).ok();
    bool readOk = false;
    outRgba.resize(static_cast<size_t>(byteCount));
    if (subOk && device.GetReadbackManager()->Register(copyTok, ticket).ok()) {
        readOk = device.GetReadbackManager()
                     ->WaitFor(ticket,
                               std::span<std::byte>(reinterpret_cast<std::byte*>(outRgba.data()),
                                                    outRgba.size()),
                               5000000000ull)
                     .ok();
    }
    if (copyTok.IsValid()) {
        (void)device.WaitForToken(copyTok, 5000000000ull);
    }
    (void)device.Destroy(clH);
    (void)device.Destroy(staging);
    return readOk;
}

float ComputeMeanAbsDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) noexcept {
    if (a.size() != b.size() || a.empty()) return 0.0f;
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); i += 4u) {
        sum += std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i]));
        sum += std::fabs(static_cast<double>(a[i + 1u]) - static_cast<double>(b[i + 1u]));
        sum += std::fabs(static_cast<double>(a[i + 2u]) - static_cast<double>(b[i + 2u]));
    }
    return static_cast<float>(sum / (static_cast<double>(a.size() / 4u) * 3.0));
}

bool TestVulkanGltfSkinningFsmAndIkGpu() {
    renderer::assets::LoadedSceneAsset gltfAsset;
    const std::string glbPath = "assets/models/animated_robot_showcase.glb";
    CHECK(renderer::assets::LoadGltfFromFile(glbPath, gltfAsset).ok(),
          "Failed to load animated_robot_showcase.glb");
    CHECK(!gltfAsset.skins.empty() && !gltfAsset.animations.empty(),
          "Robot showcase glTF must contain skin & animation");

    // Build E5 Skeleton + FSM directly from the loaded glTF 2.0 asset
    Skeleton skel;
    skel.BuildFromGltfAsset(gltfAsset);
    CHECK(skel.GetBoneCount() == gltfAsset.nodes.size(), "Skeleton bone count mismatch");
    CHECK(!skel.GetSkins().empty() && skel.GetSkins()[0].jointBoneIndices.size() >= 3u,
          "Expected >= 3 skinned arm joints in animated_robot_showcase.glb");

    const uint32_t jRoot = skel.GetSkins()[0].jointBoneIndices[0];
    const uint32_t jMid = skel.GetSkins()[0].jointBoneIndices[1];
    const uint32_t jTip = skel.GetSkins()[0].jointBoneIndices[2];

    AnimationClip gltfClip = AnimationClip::FromGltfClip(gltfAsset.animations[0]);

    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Vulkan;
    devDesc.enableDebugLayer = true;
    devDesc.framesInFlight = 2;
    devDesc.appName = "TestE5AnimationGpuSkinning";
    const std::array<rhi::QueueType, 2> reqQ{rhi::QueueType::Graphics, rhi::QueueType::Compute};
    devDesc.requestedQueues = reqQ;

    std::unique_ptr<rhi::Device> device;
    rhi::Result r = rhi::CreateDevice(devDesc, device);
    if (!r.ok() && r.code == rhi::ErrorCode::Unsupported) {
        devDesc.requestedQueues = {};
        r = rhi::CreateDevice(devDesc, device);
    }
    if (!r.ok()) {
        std::cout << "[SKIP] TestVulkanGltfSkinningFsmAndIkGpu (Vulkan unavailable: " << r.message
                  << ")\n";
        return true;
    }

    constexpr uint32_t kW = 384u;
    constexpr uint32_t kH = 256u;
    rhi::TextureDesc td{};
    td.type = rhi::TextureType::Texture2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = {kW, kH, 1u};
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::CopySrc |
               rhi::TextureUsage::Sampled;
    td.memory = rhi::MemoryType::GpuOnly;
    rhi::Handle<rhi::Texture> targetTex{};
    CHECK(device->CreateTexture(td, targetTex).ok(), "Failed to create offscreen render target");

    renderer::SceneRendererConfig cfg{};
    cfg.gltfModelPath = glbPath;
    cfg.enableBindlessMaterials = true;
    cfg.enableIbl = true;
    cfg.enableSkybox = true;
    cfg.enableCsmShadows = true;
    cfg.enableTaa = false;

    renderer::SceneRenderer sr(*device, {}, cfg);
    CHECK(sr.Initialize(rhi::Format::RGBA8Unorm).ok(), "SceneRenderer::Initialize failed");
    CHECK(sr.IsGpuSkinningActive(), "M13 GPU Compute SkinningPass must be active for robot glTF");
    sr.GetCamera().SetPosition(0.0f, 0.85f, 3.2f);
    sr.GetCamera().SetAngles(0.0f, -0.18f);

    uint64_t frameIdx = 0u;
    std::vector<Mat4> globals;
    std::vector<renderer::scene::Mat4> palette;
    std::vector<uint8_t> imgBind, imgBlended, imgIk;

    // 1. Render Bind Pose via E5 External Bone Palette -> M13 SkinningPass
    LocalPose poseBind;
    poseBind.SetFromBindPose(skel);
    skel.ComputeGlobalMatrices(poseBind, globals);
    skel.BuildSkinPalette(globals, palette);
    sr.SetExternalBonePalette(palette);
    CHECK(RenderAndReadbackRgba8(*device, sr, targetTex, kW, kH, frameIdx, imgBind),
          "Render bind pose failed");

    // 2. Render E5 Blended Pose (50% cross-fade between t=0 and t=1.6s of glTF clip)
    LocalPose pA, pB, poseBlended;
    gltfClip.SamplePose(skel, 0.0f, pA);
    gltfClip.SamplePose(skel, 1.6f, pB);
    LocalPose::Blend(pA, pB, 0.5f, poseBlended);
    skel.ComputeGlobalMatrices(poseBlended, globals);
    skel.BuildSkinPalette(globals, palette);
    sr.SetExternalBonePalette(palette);
    CHECK(RenderAndReadbackRgba8(*device, sr, targetTex, kW, kH, frameIdx, imgBlended),
          "Render E5 blended pose failed");

    // 3. Apply E5 Analytical 2-Bone IK directly onto the glTF skinned robot arm and render on GPU!
    LocalPose poseIk = poseBind;
    skel.ComputeGlobalMatrices(poseIk, globals);
    const Vec3 pRoot = globals[jRoot].ExtractTranslation();
    const Vec3 pTipBind = globals[jTip].ExtractTranslation();
    const float reach = Length(pTipBind - pRoot);
    const Vec3 ikTarget = pRoot + Vec3{reach * 0.65f, reach * 0.55f, 0.15f};
    const TwoBoneIkResult ikRes = SolveTwoBoneIk(
        skel, poseIk, {jRoot, jMid, jTip, ikTarget, pRoot + Vec3{0.0f, 0.0f, 1.0f}, 1.0f, 0.998f});
    CHECK(ikRes.solved && ikRes.residualError < 0.002f,
          "2-Bone IK on glTF skinned robot arm should solve within 2 mm");

    skel.ComputeGlobalMatrices(poseIk, globals);
    skel.BuildSkinPalette(globals, palette);
    sr.SetExternalBonePalette(palette);
    CHECK(RenderAndReadbackRgba8(*device, sr, targetTex, kW, kH, frameIdx, imgIk),
          "Render E5 2-Bone IK skinned pose failed");

    const float diffBindToBlend = ComputeMeanAbsDiff(imgBind, imgBlended);
    const float diffBindToIk = ComputeMeanAbsDiff(imgBind, imgIk);
    const float diffBlendToIk = ComputeMeanAbsDiff(imgBlended, imgIk);

    CHECK(diffBindToBlend > 0.5f, "E5 FSM blended palette should visibly deform GPU skinned glTF");
    CHECK(diffBindToIk > 0.5f && diffBlendToIk > 0.5f,
          "E5 2-Bone IK palette should visibly steer GPU skinned glTF robot arm");

    sr.ClearExternalBonePalette();
    sr.ShutdownResources();
    (void)device->Destroy(targetTex);
    (void)device->Shutdown();

    std::cout << "[PASS] TestVulkanGltfSkinningFsmAndIkGpu (Device="
              << device->GetAdapterInfo().name << ", bones=" << palette.size()
              << ", ikErr=" << (ikRes.residualError * 1000.0f)
              << "mm, diffBlend=" << diffBindToBlend << ", diffIk=" << diffBindToIk << ")\n";
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= TestBlendTree1DAnd2D();
    ok &= TestFsmCrossFadeMasksAndEvents();
    ok &= TestAnalyticalTwoBoneAndLookAtIkAccuracy();
    ok &= TestPhysicsFootPlacementOnStairsAndJsonRoundTrip();
    ok &= TestVulkanGltfSkinningFsmAndIkGpu();

    if (!ok) {
        std::cerr << "\n[E5 ANIMATION TEST SUITE FAILED]\n";
        return 1;
    }
    std::cout << "\nALL E5 ANIMATION FSM, BLEND TREE, BONE MASK & 2-BONE IK TESTS PASSED!\n";
    return 0;
}
