#include "games/sunset_harbor/src/harbor_game.h"

namespace sunset_harbor {

void HarborGame::ToggleBoardBoat(World& world) {
    if (!world.IsAlive(boatEntity_) || !world.IsAlive(playerEntity_)) return;
    sailingBoat = !sailingBoat;
    (void)TriggerHaptic(HapticPattern::BoatBoard);
    if (sailingBoat) {
        orbitCamera = false;
        playerControlCam = false;
        SetFreeCameraKeyboardEnabled(false);
        if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
            kcc->gravity = 0.0f;
            kcc->velocity = {};
            kcc->desiredMoveDir = {};
            kcc->isSwimming = false;
            kcc->isGrounded = true;
        }
        if (auto* bTr = world.TryGet<TransformComponent>(boatEntity_)) {
            const Vec3 wp = bTr->worldMatrix.ExtractTranslation();
            (void)GetAudio().PlayOneShot3D("BuoyBell", wp, 0.85f, 1.15f, audio::AudioBus::Sfx);
        }
        GetDebugUi().ShowToast("BOARDED SAILBOAT! WASD=SAIL  SHIFT=BOOST  E=DISEMBARK", 2.8f);
    } else {
        playerControlCam = true;
        SetFreeCameraKeyboardEnabled(false);
        if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
            kcc->gravity = 18.0f;
            kcc->velocity = {0.0f, 1.8f, 0.0f};
        }
        if (auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
            const Vec3 bPos = world.TryGet<TransformComponent>(boatEntity_)
                                  ? world.TryGet<TransformComponent>(boatEntity_)->position
                                  : pTr->position;
            // Step back onto jetty if close, otherwise hop safely into the water beside boat
            if (Length(bPos - Vec3{0.0f, 0.6f, 6.2f}) < 4.5f) {
                pTr->SetPosition({0.0f, 1.65f, 6.4f});
            } else {
                pTr->SetPosition(bPos + Vec3{-1.45f, 0.95f, 0.0f});
            }
        }
        GetDebugUi().ShowToast("DISEMBARKED SAILBOAT (ON FOOT / SWIM)", 2.2f);
    }
}


void HarborGame::OnKeyDown(uint32_t keyCode) {
    // E16: Keyboard 1..4 selects active branching dialogue choice; X toggles Warden dialogue
    if (GetDialogue().IsOpen()) {
        if (keyCode >= '1' && keyCode <= '4') {
            const size_t choiceIdx = static_cast<size_t>(keyCode - '1');
            (void)GetDialogue().SelectChoice(
                choiceIdx, &GetQuests(),
                [this](const gameplay::DialogueActionEvent& ev) {
                    InvokeDialogueScriptAction(ev);
                });
            return;
        }
        if (keyCode == 'X' || keyCode == 'x') {
            GetDialogue().Close();
            return;
        }
    } else if (keyCode == 'X' || keyCode == 'x') {
        OpenWardenDialogue(GetWorld());
        return;
    }
    if (keyCode == '=' || keyCode == '+') {
        SpawnDynamicProp(GetWorld());
    } else if (keyCode == '-') {
        DespawnLastProp(GetWorld());
    } else if (keyCode == 'G' || keyCode == 'g') {
        SpawnStreamedGltfProp(GetWorld());
    } else if (keyCode == 'U' || keyCode == 'u') {
        const uint32_t freed = GetAssets().CollectUnused(GetRenderer());
        char buf[64];
        std::snprintf(buf, sizeof(buf), "ASSET GC RECLAIMED: %u", freed);
        GetDebugUi().ShowToast(buf, 2.0f, false);
    } else if (keyCode == 'M' || keyCode == 'm') {
        const bool muted = GetAudio().ToggleMasterMute();
        GetDebugUi().ShowToast(muted ? "AUDIO: MUTED" : "AUDIO: UNMUTED", 1.8f);
    } else if (keyCode == 'H' || keyCode == 'h') {
        if (!GetScripts().ForceReload(GetWorld(), &GetAudio(), &GetDebugUi())) {
            GetDebugUi().ShowToast("NO GAMEPLAY .SO TO RELOAD", 2.0f, true);
        }
    } else if ((keyCode == 'E' || keyCode == 'e') &&
               (!GetEditor().IsEnabled() || GetEditor().IsInPlayMode())) {
        ToggleBoardBoat(GetWorld());
    } else if ((keyCode == 'F' || keyCode == 'f') &&
               (!GetEditor().IsEnabled() || GetEditor().IsInPlayMode())) {
        if (auto* tc = GetWorld().TryGet<TerrainComponent>(terrainEntity_)) {
            if (!tc->enabled) {
                tc->enabled = true;
                tc->foliageDensity = 0.68f;
                tc->dirty = true;
                GetDebugUi().ShowToast("ISLAND TERRAIN + WIND FOLIAGE: ON", 2.0f);
            } else if (tc->foliageDensity > 0.1f) {
                tc->foliageDensity = 0.0f;
                GetDebugUi().ShowToast("WIND FOLIAGE: OFF (TERRAIN ONLY)", 2.0f);
            } else {
                tc->enabled = false;
                GetDebugUi().ShowToast("ISLAND TERRAIN: OFF (OPEN OCEAN)", 2.0f);
            }
        }
    } else if (keyCode == 'T' || keyCode == 't') {
        if (auto* at = GetWorld().TryGet<AtmosphereComponent>(atmosphereEntity_)) {
            at->timeOfDayCycle = !at->timeOfDayCycle;
            at->timeOfDaySpeed = 8.0f;
            at->dirty = true;
            GetDebugUi().ShowToast(
                at->timeOfDayCycle ? "DYNAMIC DAY-NIGHT CYCLE: ON"
                                   : "DYNAMIC DAY-NIGHT CYCLE: PAUSED",
                2.0f);
        }
    } else if (keyCode == 'N' || keyCode == 'n') {
        ApplyWeatherPreset(GetWorld(), weatherPreset + 1u);
    } else if (keyCode == 'B' || keyCode == 'b') {
        SpawnPhysicsCrate(GetWorld());
    } else if (keyCode == 'R' || keyCode == 'r') {
        if (auto* anim = GetWorld().TryGet<AnimatorComponent>(playerEntity_)) {
            const bool on = anim->upperBodyWaveWeight <= 0.5f;
            anim->upperBodyWaveWeight = on ? 1.0f : 0.0f;
            GetDebugUi().ShowToast(on ? "UPPER-BODY WAVE MASK: ON"
                                      : "UPPER-BODY WAVE MASK: OFF",
                                   1.8f);
        }
    } else if (keyCode == 'C' || keyCode == 'c') {
        playerControlCam = !playerControlCam;
        if (playerControlCam) {
            orbitCamera = false;
        }
        SetFreeCameraKeyboardEnabled(!playerControlCam);
        GetDebugUi().ShowToast(playerControlCam ? "KCC PLAYER CAM: ON (WASD+SPACE)"
                                                : "FREE CAMERA: ON (IJKL+SPACE FOR KCC)",
                               2.2f);
    } else if (keyCode == 'O' || keyCode == 'o') {
        orbitCamera = !orbitCamera;
        if (orbitCamera) {
            playerControlCam = false;
            SetFreeCameraKeyboardEnabled(true);
        }
        GetDebugUi().ShowToast(orbitCamera ? "CAMERA ORBIT: ON" : "CAMERA ORBIT: OFF", 1.8f);
    } else if (keyCode == 'V' || keyCode == 'v') {
        if (auto* r = GetRenderer()) {
            r->CycleDebugViewMode();
            GetDebugUi().ShowToast(std::string("VIEW: ") +
                                       renderer::DebugViewModeName(r->GetDebugViewMode()),
                                   1.8f);
        }
    } else if (keyCode == '0') {
        if (auto* r = GetRenderer()) {
            r->SetDebugViewMode(renderer::DebugViewMode::Final);
        }
    } else if (keyCode == 'S' || keyCode == 's') {
        SaveSceneToVfs(GetWorld());
    } else if (keyCode == 'L' || keyCode == 'l') {
        LoadSceneFromVfs(GetWorld());
    } else if (keyCode == 'Y' || keyCode == 'y') {
        if (auto* r = GetRenderer()) {
            const bool next = !r->IsVisBufferActive();
            if (r->SetVisBufferEnabled(next)) {
                GetDebugUi().ShowToast(next ? "VISBUFFER: ON" : "FORWARD+: ON", 1.8f);
            }
        }
    } else if (keyCode == 'K' || keyCode == 'k') {
        if (auto* r = GetRenderer()) {
            const bool next = !r->IsParticlesActive();
            if (r->SetParticlesEnabled(next)) {
                GetDebugUi().ShowToast(next ? "GPU PARTICLES (E9): ON"
                                            : "GPU PARTICLES (E9): OFF",
                                       1.8f);
            }
        }
    }
}


void HarborGame::OnFilesDropped(const std::vector<std::string>& paths) {
    for (const auto& p : paths) {
        if (p.size() >= 4u &&
            (p.substr(p.size() - 4u) == ".glb" ||
             (p.size() >= 5u && p.substr(p.size() - 5u) == ".gltf"))) {
            SpawnStreamedGltfProp(GetWorld(), p);
            GetDebugUi().ShowToast("STREAMED DROPPED GLTF", 2.2f, false);
        }
    }
}


void HarborGame::OnFixedUpdate(World& world, float fixedDt) {
    simTime_ += fixedDt;

    // 1. Animate 3-level hierarchy: OrreryRoot -> OrbitalArm[i] -> MoonSatellite[i][j]
    if (auto* rootTr = world.TryGet<TransformComponent>(orreryRoot_)) {
        const float bobY = 2.55f + 0.22f * std::sin(simTime_ * 1.4f);
        rootTr->SetPosition({0.0f, bobY, 0.0f});
        rootTr->SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, simTime_ * 0.55f));
    }
    for (size_t i = 0; i < armRoots_.size(); ++i) {
        if (auto* armTr = world.TryGet<TransformComponent>(armRoots_[i])) {
            const float spin = simTime_ * (1.35f + 0.35f * static_cast<float>(i));
            armTr->SetRotation(Quat::FromAxisAngle({0.0f, 1.0f, 0.0f}, spin));
        }
    }

    // 2. Drive E8 Sailboat Helm OR E4 Playable Character Controller (KCC)
    const auto& gp = GetGameplayInput();
    if (sailingBoat) {
        if (auto* bTr = world.TryGet<TransformComponent>(boatEntity_)) {
            if (auto* bRb = world.TryGet<RigidBodyComponent>(boatEntity_)) {
                float throttle = (std::fabs(gp.wasdForward) > 0.01f) ? gp.wasdForward
                                                                     : gp.altForward;
                float steer = (std::fabs(gp.wasdRight) > 0.01f) ? gp.wasdRight : gp.altRight;
                const Vec3 fwd = Normalize(Quat::RotateVec(bTr->rotation, {0.0f, 0.0f, 1.0f}),
                                           {0.0f, 0.0f, 1.0f});
                const float thrustMult = gp.sprint ? 12.8f : 8.4f;
                if (std::fabs(throttle) > 0.01f) {
                    bRb->AddForce({fwd.x * throttle * bRb->mass * thrustMult, 0.0f,
                                   fwd.z * throttle * bRb->mass * thrustMult});
                }
                // Smooth nautical rudder yaw steering while FFT waves pitch & roll naturally
                const float targetYawVel = -steer * 1.45f;
                bRb->angularVelocity.y += (targetYawVel - bRb->angularVelocity.y) *
                                          std::min(1.0f, fixedDt * 4.5f);
                // Lateral keel damping prevents sideways sliding during turns
                const Vec3 right = Normalize(Quat::RotateVec(bTr->rotation, {1.0f, 0.0f, 0.0f}),
                                             {1.0f, 0.0f, 0.0f});
                const float sideVel = Dot(bRb->linearVelocity, right);
                bRb->linearVelocity -= right * (sideVel * std::min(1.0f, fixedDt * 3.8f));
                bRb->WakeUp();

                // Rhythmic bow-wave splash sound & dynamic GPU bow spray scaling with boat speed
                boatSplashTimer_ += fixedDt;
                const float hSpeed = std::sqrt(bRb->linearVelocity.x * bRb->linearVelocity.x +
                                               bRb->linearVelocity.z * bRb->linearVelocity.z);
                if (auto* bPe = world.TryGet<ParticleEmitterComponent>(boatEntity_)) {
                    bPe->spawnRatePerSec = std::clamp(85.0f + hSpeed * 95.0f, 85.0f, 520.0f);
                }
                if (hSpeed > 2.4f && boatSplashTimer_ >= 0.85f) {
                    boatSplashTimer_ = 0.0f;
                    const Vec3 bowPos = bTr->position + fwd * 1.4f;
                    (void)GetAudio().PlayOneShot3D("WaterSplash", bowPos, 0.45f, 0.92f,
                                                   audio::AudioBus::Sfx);
                    const float sprayRgb[3] = {0.90f, 0.96f, 1.0f};
                    GetParticles().SpawnBurst(bowPos, 48u, sprayRgb, 2.8f, 0.12f, false, 0.95f,
                                              0.75f, true);
                }
            }
            // Keep 15-bone captain standing cleanly at the sailboat helm
            if (auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
                const Vec3 helmPos =
                    bTr->position + Quat::RotateVec(bTr->rotation, {0.0f, 0.88f, -0.10f});
                pTr->SetPosition(helmPos);
                pTr->SetRotation(bTr->rotation);
            }
        }
        if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
            kcc->gravity = 0.0f;
            kcc->velocity = {};
            kcc->desiredMoveDir = {};
            kcc->isGrounded = true;
            kcc->isSwimming = false;
        }
    } else if (auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
        float fwdIn = gp.altForward;
        float rightIn = gp.altRight;
        if (playerControlCam) {
            fwdIn = (std::fabs(gp.wasdForward) > 0.01f) ? gp.wasdForward : gp.altForward;
            rightIn = (std::fabs(gp.wasdRight) > 0.01f) ? gp.wasdRight : gp.altRight;
        }
        if (auto* r = GetRenderer()) {
            const auto f = r->GetCamera().GetForwardDir();
            Vec3 camFwd{f.x, 0.0f, f.z};
            camFwd = Normalize(camFwd, {0.0f, 0.0f, -1.0f});
            Vec3 camRight = Normalize(Cross(camFwd, {0.0f, 1.0f, 0.0f}), {1.0f, 0.0f, 0.0f});
            kcc->desiredMoveDir = camFwd * fwdIn + camRight * rightIn;
        } else {
            kcc->desiredMoveDir = {rightIn, 0.0f, -fwdIn};
        }
        kcc->sprint = gp.sprint;
        if (ConsumeJumpPressed()) {
            kcc->jumpRequested = true;
        }
    }
    // Keep PlayerCharacter Head LookAt IK tracking the live camera position!
    if (auto* anim = world.TryGet<AnimatorComponent>(playerEntity_)) {
        if (auto* r = GetRenderer()) {
            const auto cp = r->GetCamera().GetPosition();
            anim->lookAtTarget = {cp.x, cp.y, cp.z};
        }
    }

    // 3. Gently bob non-physics spawned props above the harbor deck
    for (size_t i = 0; i < spawnedProps_.size(); ++i) {
        if (world.Has<RigidBodyComponent>(spawnedProps_[i])) continue;
        if (auto* tr = world.TryGet<TransformComponent>(spawnedProps_[i])) {
            const float phase = simTime_ * 1.9f + static_cast<float>(i) * 0.9f;
            Vec3 p = tr->position;
            p.y = 1.45f + 0.28f * std::sin(phase);
            tr->SetPosition(p);
        }
    }
}


void HarborGame::OnUpdate(World& world, float dtSeconds, const renderer::scene::CameraInputState& camInput,
              bool uiCapturesMouse) {
    const bool playMode = !GetEditor().IsEnabled() || GetEditor().IsInPlayMode();
    if (!playMode) {
        // In Editor Edit mode, yield camera freely to mouse/WASD editing unless user toggles orbit
        SetFreeCameraKeyboardEnabled(true);
        return;
    }
    // E16: Tick Harbor Warden XTScript module (zero-compile, sandboxed instruction quota)
    if (GetXtScript().HasFunction("harbor_keeper", "onTick")) {
        const std::vector<script::XtValue> tickArgs = {
            script::XtValue::Number(
                wardenEntity_.IsValid() ? static_cast<double>(wardenEntity_.Pack()) : 0.0),
            script::XtValue::Number(static_cast<double>(dtSeconds)),
            script::XtValue::Number(static_cast<double>(lastCollectedBeacons_)),
        };
        (void)GetXtScript().CallFunction("harbor_keeper", "onTick", tickArgs);
    }
    SetFreeCameraKeyboardEnabled(!playerControlCam && !sailingBoat);
    // E13: Smooth two-finger pinch-to-zoom / mouse-wheel camera distance zoom
    if (!uiCapturesMouse) {
        const float zDelta = GetGameplayInput().zoomDelta;
        if (std::fabs(zDelta) > 1e-4f) {
            playerCamZoomDist_ =
                PinchGestureRecognizer::ApplyZoomDelta(playerCamZoomDist_, zDelta, 2.6f, 12.0f);
        }
    }
    if (!uiCapturesMouse && !playerControlCam && !sailingBoat &&
        (camInput.moveForward != 0.0f || camInput.moveRight != 0.0f ||
         camInput.moveUp != 0.0f)) {
        orbitCamera = false;
    }
    if (sailingBoat) {
        hasPlayerCam_ = false;
        if (const auto* bTr = world.TryGet<TransformComponent>(boatEntity_)) {
            if (auto* r = GetRenderer()) {
                const Vec3 bp = bTr->worldMatrix.ExtractTranslation();
                Vec3 fwd = Quat::RotateVec(bTr->rotation, {0.0f, 0.0f, 1.0f});
                fwd.y = 0.0f;
                fwd = Normalize(fwd, {0.0f, 0.0f, 1.0f});
                const float boatZoom = std::clamp(playerCamZoomDist_ * 1.45f, 4.5f, 15.0f);
                const Vec3 desiredEye =
                    bp - fwd * boatZoom + Vec3{0.0f, 1.6f + boatZoom * 0.30f, 0.0f};
                if (!hasChaseCam_) {
                    chaseCamPos_ = desiredEye;
                    hasChaseCam_ = true;
                } else {
                    const float alpha = 1.0f - std::exp(-dtSeconds * 5.2f);
                    chaseCamPos_ = Lerp(chaseCamPos_, desiredEye, alpha);
                }
                const Vec3 target = bp + fwd * 1.8f + Vec3{0.0f, 1.15f, 0.0f};
                const Vec3 d = target - chaseCamPos_;
                const float horiz = std::sqrt(d.x * d.x + d.z * d.z);
                r->GetCamera().SetPosition(chaseCamPos_.x, chaseCamPos_.y, chaseCamPos_.z);
                r->GetCamera().SetAngles(std::atan2(d.x, -d.z),
                                         std::atan2(d.y, std::max(horiz, 1e-4f)));
            }
        }
    } else if (playerControlCam) {
        hasChaseCam_ = false;
        if (!uiCapturesMouse && (camInput.rawMouseDx != 0.0f || camInput.rawMouseDy != 0.0f)) {
            playerCamYaw_ -= camInput.rawMouseDx * 0.0045f;
            playerCamPitchOff_ =
                std::clamp(playerCamPitchOff_ + camInput.rawMouseDy * 0.006f, -1.2f, 2.2f);
        }
        if (const auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
            if (auto* r = GetRenderer()) {
                // Use FixedClock-interpolated player position (prevents 60Hz/120Hz beat judder)
                const float interpAlpha =
                    std::clamp(static_cast<float>(GetClock().GetInterpAlpha()), 0.0f, 1.0f);
                const Vec3 curP = pTr->worldMatrix.ExtractTranslation();
                const Vec3 rawP = pTr->hasPrevSnapshot
                                      ? Lerp(pTr->prevWorldMatrix.ExtractTranslation(), curP,
                                             interpAlpha)
                                      : curP;
                const Vec3 desiredTarget = rawP + Vec3{0.0f, 0.55f, 0.0f};
                Vec3 desiredEye =
                    desiredTarget + Vec3{std::sin(playerCamYaw_) * playerCamZoomDist_,
                                         0.45f * playerCamZoomDist_ + playerCamPitchOff_,
                                         std::cos(playerCamYaw_) * playerCamZoomDist_};
                // Keep 3rd-person camera cleanly above sloped hillsides behind the player
                float camGroundY = 0.0f;
                Vec3 camGroundN{};
                if (GetPhysics().SampleTerrainHeight(desiredEye.x, desiredEye.z, camGroundY,
                                                     camGroundN)) {
                    desiredEye.y = std::max(desiredEye.y, camGroundY + 1.25f);
                }
                if (!hasPlayerCam_) {
                    playerCamTarget_ = desiredTarget;
                    playerCamEye_ = desiredEye;
                    hasPlayerCam_ = true;
                } else {
                    // Critically-damped framing: crisp XZ follow, silky damped Y on hills
                    const float kXZ = 1.0f - std::exp(-dtSeconds * 18.0f);
                    const float kY = 1.0f - std::exp(-dtSeconds * 9.5f);
                    const float kEyeXZ = 1.0f - std::exp(-dtSeconds * 16.0f);
                    const float kEyeY = 1.0f - std::exp(-dtSeconds * 9.0f);
                    playerCamTarget_.x = Lerp(playerCamTarget_.x, desiredTarget.x, kXZ);
                    playerCamTarget_.y = Lerp(playerCamTarget_.y, desiredTarget.y, kY);
                    playerCamTarget_.z = Lerp(playerCamTarget_.z, desiredTarget.z, kXZ);
                    playerCamEye_.x = Lerp(playerCamEye_.x, desiredEye.x, kEyeXZ);
                    playerCamEye_.y = Lerp(playerCamEye_.y, desiredEye.y, kEyeY);
                    playerCamEye_.z = Lerp(playerCamEye_.z, desiredEye.z, kEyeXZ);
                }
                const Vec3 d = playerCamTarget_ - playerCamEye_;
                const float horiz = std::sqrt(d.x * d.x + d.z * d.z);
                r->GetCamera().SetPosition(playerCamEye_.x, playerCamEye_.y, playerCamEye_.z);
                r->GetCamera().SetAngles(std::atan2(d.x, -d.z),
                                         std::atan2(d.y, std::max(horiz, 1e-4f)));
            }
        }
    } else if (orbitCamera) {
        hasChaseCam_ = false;
        hasPlayerCam_ = false;
        orbitAngle_ += dtSeconds * 0.22f;
        if (auto* r = GetRenderer()) {
            constexpr float kRadius = 12.6f;
            const float cx = std::sin(orbitAngle_) * kRadius;
            const float cz = std::cos(orbitAngle_) * kRadius + 2.2f;
            const float cy = 5.45f + 0.30f * std::sin(orbitAngle_ * 0.7f);
            const float dx = -cx;
            const float dy = 1.35f - cy;
            const float dz = 2.2f - cz;
            const float horiz = std::sqrt(dx * dx + dz * dz);
            const float yaw = std::atan2(dx, -dz);
            const float pitch = std::atan2(dy, std::max(horiz, 1e-4f));
            r->GetCamera().SetPosition(cx, cy, cz);
            r->GetCamera().SetAngles(yaw, pitch);
        }
    }
}


}  // namespace sunset_harbor
