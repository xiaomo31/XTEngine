#include "games/sunset_harbor/src/harbor_game.h"

namespace sunset_harbor {

void HarborGame::OnBuildPlayHud(World& world, renderer::ui::DebugUiContext& ui,
                    renderer::SceneRenderer& renderer,
                    const BridgeSyncStats& stats) {
    // Count collectible Sea-Beacons & locate nearest uncollected beacon
    uint32_t collected = 0u;
    uint32_t total = 0u;
    float nearestDist = 1e9f;
    Vec3 playerPos{};
    if (const auto* pTr = world.TryGet<TransformComponent>(playerEntity_)) {
        playerPos = pTr->worldMatrix.ExtractTranslation();
    }
    world.ForEach<ScriptBehaviorComponent>(
        [&](EntityId eid, const ScriptBehaviorComponent& sb) {
            if (sb.scriptClass != "SeaCrystalCollectible") return;
            ++total;
            if (sb.stateTag != 0) {
                ++collected;
            } else if (const auto* tr = world.TryGet<TransformComponent>(eid)) {
                const float d = Length(tr->worldMatrix.ExtractTranslation() - playerPos);
                if (d < nearestDist) nearestDist = d;
            }
        });

    const auto rStats = renderer.GetLastFrameStats();
    const auto au = GetAudio().GetStats();
    const auto sc = GetScripts().GetStats(&world);
    static const char* kWeatherNames[4] = {
        "SUNSET SWELL", "STORMY NIGHT", "GOLDEN DAWN", "TROPICAL NOON",
    };
    const bool inspShown = !GetEditor().GetHideEditorPanelsInPlayMode();
    const float panelY = inspShown ? 10.0f : 14.0f;
    const float panelX = inspShown ? 372.0f : 14.0f;

    if (ui.BeginPanel("e8_play_hud", "XTENGINE E8 — SUNSET HARBOR", panelX, panelY, 342.0f,
                      296.0f)) {
        char line[128];
        if (total > 0u && collected >= total) {
            std::snprintf(line, sizeof(line), "SEA BEACONS: %u/%u [HARBOR COMPLETE!]",
                          collected, total);
            ui.Label(line, {1.0f, 0.88f, 0.34f, 1.0f});
        } else {
            std::snprintf(line, sizeof(line), "SEA BEACONS: %u/%u  (NEAREST: %.1fM)",
                          collected, total, nearestDist < 1e6f ? nearestDist : 0.0f);
            ui.Label(line, {0.36f, 0.96f, 0.88f, 1.0f});
        }

        const char* modeStr = "ON FOOT (WASD+SPACE)";
        float spd = 0.0f;
        if (sailingBoat) {
            modeStr = "SAILING BOAT (WASD+SHIFT)";
            if (const auto* rb = world.TryGet<RigidBodyComponent>(boatEntity_)) {
                spd = std::sqrt(rb->linearVelocity.x * rb->linearVelocity.x +
                                rb->linearVelocity.z * rb->linearVelocity.z);
            }
        } else if (const auto* kcc = world.TryGet<CharacterControllerComponent>(playerEntity_)) {
            if (kcc->isSwimming) modeStr = "SWIMMING IN FFT OCEAN";
            spd = std::sqrt(kcc->velocity.x * kcc->velocity.x +
                            kcc->velocity.z * kcc->velocity.z);
        }
        std::snprintf(line, sizeof(line), "MODE: %s | %.1f M/S", modeStr, spd);
        ui.Label(line, {0.96f, 0.86f, 0.52f, 1.0f});

        float sunElev = 7.5f;
        bool dayCycle = false;
        if (const auto* at = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
            sunElev = at->sunElevationDeg;
            dayCycle = at->timeOfDayCycle;
        }
        std::snprintf(line, sizeof(line), "%s | SUN:%.0fDEG | CYCLE:%s",
                      kWeatherNames[weatherPreset % 4u], sunElev, dayCycle ? "ON" : "OFF");
        ui.Label(line, {0.76f, 0.88f, 0.98f, 1.0f});

        std::snprintf(line, sizeof(line), "GPU:%.2fMS | SLOTS:%u | AUD:%s %uV | SO:v%u",
                      rStats.gpuTotalMs, stats.activeMeshInstances, au.backendName.c_str(),
                      au.activeVoices, sc.moduleVersion);
        ui.Label(line, {0.66f, 0.94f, 0.72f, 1.0f});

        ui.Separator();

        const int r1 = ui.ButtonRow2(
            "hud_boat", sailingBoat ? "DISEMBARK (E)" : "BOARD BOAT (E)", sailingBoat,
            "hud_cam", playerControlCam ? "FREE CAM (C)" : "3RD CAM (C)", playerControlCam);
        if (r1 == 1) {
            ToggleBoardBoat(world);
        } else if (r1 == 2) {
            if (sailingBoat) ToggleBoardBoat(world);
            playerControlCam = !playerControlCam;
            orbitCamera = false;
            SetFreeCameraKeyboardEnabled(!playerControlCam);
        }

        const int r2 = ui.ButtonRow2("hud_day", dayCycle ? "PAUSE DAY (T)" : "DAY CYCLE (T)",
                                     dayCycle, "hud_wx", "WEATHER (N)", false);
        if (r2 == 1) {
            if (auto* at = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
                at->timeOfDayCycle = !at->timeOfDayCycle;
                at->timeOfDaySpeed = 8.0f;
                at->dirty = true;
            }
        } else if (r2 == 2) {
            ApplyWeatherPreset(world, weatherPreset + 1u);
        }

        const int r3 = ui.ButtonRow2("hud_ed", "3D EDITOR (P)", false, "hud_insp",
                                     inspShown ? "HIDE INSPECTOR" : "INSPECTOR", inspShown);
        if (r3 == 1) {
            if (auto* r = GetRenderer()) {
                (void)GetEditor().ExitPie(world, GetBridge(), *r, &GetAssets(), &ui);
            }
        } else if (r3 == 2) {
            GetEditor().SetHideEditorPanelsInPlayMode(inspShown);
        }

        const int r4 = ui.ButtonRow2("hud_crate", "DROP CRATE (B)", false, "hud_mute",
                                     au.masterMuted ? "UNMUTE (M)" : "MUTE (M)",
                                     au.masterMuted);
        if (r4 == 1) SpawnPhysicsCrate(world);
        if (r4 == 2) (void)GetAudio().ToggleMasterMute();
    }
    ui.EndPanel();

    // Android touchscreen ergonomic bottom-right action pad (right thumb: JUMP / WAVE / BOAT)
    if (IsAndroidNativeWindow()) {
        const rhi::Extent2D fb = GetFramebufferExtent();
        const float fbW = static_cast<float>(fb.width);
        const float fbH = static_cast<float>(fb.height);
        const float padW = 198.0f;
        const float padH = 148.0f;
        const float padX = std::max(370.0f, fbW - padW - 18.0f);
        const float padY = std::max(14.0f, fbH - padH - 18.0f);
        if (ui.BeginPanel("e8_touch_pad", "TOUCH CONTROLS", padX, padY, padW, padH)) {
            ui.Label("L-STICK:MOVE | DRAG:LOOK", {0.72f, 0.88f, 0.96f, 1.0f});
            const int ta1 = ui.ButtonRow2(
                "touch_jump", sailingBoat ? "BOOST" : "JUMP", true,
                "touch_boat", sailingBoat ? "DISEMBARK" : "SAIL BOAT", sailingBoat);
            if (ta1 == 1) {
                TriggerJump();
            } else if (ta1 == 2) {
                ToggleBoardBoat(world);
            }
            const int ta2 = ui.ButtonRow2("touch_wave", "WAVE", false, "touch_crate",
                                          "+CRATE", false);
            if (ta2 == 1) {
                if (auto* anim = world.TryGet<AnimatorComponent>(playerEntity_)) {
                    const bool on = anim->upperBodyWaveWeight <= 0.5f;
                    anim->upperBodyWaveWeight = on ? 1.0f : 0.0f;
                    ui.ShowToast(on ? "WAVE MASK: ON" : "WAVE MASK: OFF", 1.5f);
                }
            } else if (ta2 == 2) {
                SpawnPhysicsCrate(world);
            }
        }
        ui.EndPanel();
    }
}


bool HarborGame::OnBuildFlexUi(World& world, ui::SdfFontAtlas& font, float viewportW, float viewportH,
                   const ui::UiPointerState& pointer,
                   std::vector<renderer::passes::HudVertex>& outOverlayVerts) {
    if (viewportW < 420.0f || viewportH < 240.0f) return false;

    uint32_t collected = 0u;
    uint32_t total = 0u;
    world.ForEach<ScriptBehaviorComponent>(
        [&](EntityId, const ScriptBehaviorComponent& sb) {
            if (sb.scriptClass != "SeaCrystalCollectible") return;
            ++total;
            if (sb.stateTag != 0) ++collected;
        });
    // E13 + E15: Tactile haptic feedback & atomic AutoSave (Slot 0) when collecting a Sea Beacon
    if (collected > lastCollectedBeacons_) {
        (void)TriggerHaptic(HapticPattern::BeaconCollect);
        lastCollectedBeacons_ = collected;
        SaveGameToSlot(world, streaming::SaveGameManager::kAutoSaveSlot, true);
    } else {
        lastCollectedBeacons_ = collected;
    }

    const ui::SafeAreaInsets safe{16.0f, 14.0f, 16.0f, 16.0f};
    bool captured = false;
    std::vector<std::string> clicked;

    // E13: 一键沉浸纯净观景模式 — 仅保留底部居中极简半透明展开胶囊
    if (GetHudCollapse().IsImmersive()) {
        auto pill = ui::UiCanvas::MakePanel("e13_restore_pill", ui::FlexDirection::Row,
                                            {0.04f, 0.08f, 0.14f, 0.56f}, 8.0f, 6.0f, 6.0f);
        pill.interactive = true;
        pill.style.anchor = ui::FlexAnchor::BottomCenter;
        pill.style.borderColor = {0.38f, 0.84f, 0.98f, 0.60f};
        pill.AddChild(ui::UiCanvas::MakeButton("btn_restore_hud",
                                               chineseUi_ ? "展开界面  (HUD)" : "SHOW HUD",
                                               15.0f, {0.12f, 0.24f, 0.36f, 0.78f}));
        ui::UiCanvas::EvaluateAndEmit(pill, font, viewportW, viewportH, safe, pointer,
                                      outOverlayVerts, &clicked, &captured);
        for (const auto& cid : clicked) {
            if (cid == "btn_restore_hud") {
                ToggleImmersiveHud();
            }
        }
        return captured;
    }

    // 1. 底部居中弹性 Flex 双语 HUD（TrueType SDF 中英矢量字体 + 安全区适配 + 单 DrawCall 合批）
    auto bar = ui::UiCanvas::MakePanel("e12_flex_bar", ui::FlexDirection::Column,
                                       {0.05f, 0.09f, 0.16f, 0.84f}, 14.0f, 9.0f, 6.0f);
    bar.interactive = true;
    bar.style.anchor = ui::FlexAnchor::BottomCenter;
    bar.style.minWidth = std::min(480.0f, viewportW * 0.62f);
    bar.style.borderColor = {0.98f, 0.72f, 0.30f, 0.78f};

    auto topRow = ui::UiCanvas::MakePanel("e12_top_row", ui::FlexDirection::Row,
                                          {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
    topRow.style.borderWidth = 0.0f;
    topRow.style.align = ui::FlexAlign::Center;
    topRow.style.justify = ui::FlexJustify::SpaceBetween;

    char titleBuf[160];
    if (chineseUi_) {
        std::snprintf(titleBuf, sizeof(titleBuf), "日落海岛港口  |  信标 %u/%u  |  灯笼 %u",
                      collected, total, spawnedLanternCount_);
    } else {
        std::snprintf(titleBuf, sizeof(titleBuf),
                      "SUNSET HARBOR  |  BEACONS %u/%u  |  LANTERNS %u", collected, total,
                      spawnedLanternCount_);
    }
    auto titleLbl = ui::UiCanvas::MakeLabel("e12_title", titleBuf, 18.0f,
                                            {1.0f, 0.92f, 0.68f, 1.0f});
    titleLbl.style.flexGrow = 1.0f;
    topRow.AddChild(std::move(titleLbl));

    auto btnLang = ui::UiCanvas::MakeButton("btn_lang", chineseUi_ ? "EN" : "中文", 15.0f,
                                            {0.16f, 0.28f, 0.44f, 0.92f});
    auto btnTalk = ui::UiCanvas::MakeButton(
        "btn_talk_warden", chineseUi_ ? "对话" : "TALK", 15.0f,
        GetDialogue().IsOpen() ? ui::UiColor{0.52f, 0.36f, 0.14f, 0.96f}
                               : ui::UiColor{0.28f, 0.34f, 0.16f, 0.94f});
    auto btnSpawn = ui::UiCanvas::MakeButton(
        "btn_prefab_spawn", chineseUi_ ? "+灯笼" : "+PREFAB", 15.0f,
        {0.22f, 0.34f, 0.24f, 0.94f});
    auto btnClean = ui::UiCanvas::MakeButton("btn_immersive", chineseUi_ ? "沉浸" : "CLEAN",
                                             15.0f, {0.14f, 0.30f, 0.34f, 0.94f});
    auto btnMenu = ui::UiCanvas::MakeButton("btn_pause_menu", chineseUi_ ? "菜单" : "MENU",
                                            15.0f, {0.34f, 0.22f, 0.16f, 0.94f});
    topRow.AddChild(std::move(btnLang));
    topRow.AddChild(std::move(btnTalk));
    topRow.AddChild(std::move(btnSpawn));
    topRow.AddChild(std::move(btnClean));
    topRow.AddChild(std::move(btnMenu));
    bar.AddChild(std::move(topRow));

    const float frac =
        (total > 0u) ? (static_cast<float>(collected) / static_cast<float>(total)) : 0.0f;
    auto prog = ui::UiCanvas::MakeProgressBar("e12_beacon_prog", frac, 8.0f,
                                              {0.98f, 0.76f, 0.28f, 0.96f});
    bar.AddChild(std::move(prog));

    ui::UiCanvas::EvaluateAndEmit(bar, font, viewportW, viewportH, safe, pointer,
                                  outOverlayVerts, &clicked, &captured);

    // 1b. E16: 右上/顶部轻量化任务追踪徽章（显示当前主线委托进度，单 DrawCall 合批）
    if (const auto* q = GetQuests().GetTrackedQuest()) {
        auto qPanel = ui::UiCanvas::MakePanel("e16_quest_tracker", ui::FlexDirection::Column,
                                              {0.05f, 0.09f, 0.16f, 0.80f}, 12.0f, 8.0f, 4.0f);
        qPanel.interactive = false;
        qPanel.style.anchor = ui::FlexAnchor::TopRight;
        qPanel.style.minWidth = 260.0f;
        qPanel.style.borderColor = (q->state == gameplay::QuestState::Completed)
                                       ? ui::UiColor{0.34f, 0.92f, 0.54f, 0.85f}
                                       : ui::UiColor{0.98f, 0.78f, 0.32f, 0.82f};
        const std::string qTitle =
            (chineseUi_ ? "委托: " : "QUEST: ") +
            (chineseUi_ ? q->def.titleZh : q->def.titleEn);
        qPanel.AddChild(ui::UiCanvas::MakeLabel("qt_title", qTitle, 14.5f,
                                                {1.0f, 0.90f, 0.56f, 1.0f}));
        char qSub[192];
        if (q->state == gameplay::QuestState::NotStarted) {
            std::snprintf(qSub, sizeof(qSub), "%s",
                          chineseUi_ ? "点击「对话」或按 X 与港口守望者交谈"
                                     : "Click TALK or press X to speak with Warden");
        } else if (q->state == gameplay::QuestState::Completed) {
            std::snprintf(qSub, sizeof(qSub), "%s",
                          chineseUi_ ? "已完成！日落港航道已重现光明"
                                     : "COMPLETED! Sunset Harbor shines bright");
        } else if (const auto* st = q->GetCurrentStage(); st && !st->objectives.empty()) {
            const auto& ob = st->objectives.front();
            std::snprintf(qSub, sizeof(qSub), "%s (%d/%d)",
                          (chineseUi_ ? ob.titleZh : ob.titleEn).c_str(), ob.currentCount,
                          ob.targetCount);
        } else {
            std::snprintf(qSub, sizeof(qSub), "%s", chineseUi_ ? "进行中" : "In Progress");
        }
        qPanel.AddChild(ui::UiCanvas::MakeLabel("qt_obj", qSub, 13.5f,
                                                {0.76f, 0.94f, 0.98f, 1.0f}));
        bool qCap = false;
        ui::UiCanvas::EvaluateAndEmit(qPanel, font, viewportW, viewportH, safe, pointer,
                                      outOverlayVerts, nullptr, &qCap);
    }

    // 1c. E16: 中英分支 NPC 对话气泡（位于底部 HUD 上方，支持触屏点选与键盘 1..4）
    if (GetDialogue().IsOpen() && !pauseMenuOpen_) {
        const bool dlgCap = GetDialogue().BuildFlexUi(
            font, viewportW, viewportH, pointer, chineseUi_, &GetQuests(), outOverlayVerts,
            [this](const gameplay::DialogueActionEvent& ev) {
                InvokeDialogueScriptAction(ev);
            });
        captured = captured || dlgCap;
    }

    // 2. 居中双语暂停、多槽位原子存档、预制体工坊与 E13/E15 实机调优面板（Flex 弹性列布局）
    if (pauseMenuOpen_) {
        auto menu = ui::UiCanvas::MakePanel("e12_pause_menu", ui::FlexDirection::Column,
                                            {0.04f, 0.07f, 0.13f, 0.94f}, 16.0f, 12.0f, 7.0f);
        menu.interactive = true;
        menu.style.anchor = ui::FlexAnchor::Center;
        menu.style.minWidth = std::min(480.0f, viewportW - 44.0f);
        menu.style.borderWidth = 2.0f;
        menu.style.borderColor = {0.32f, 0.84f, 0.98f, 0.85f};

        auto hdr = ui::UiCanvas::MakeLabel(
            "menu_hdr",
            chineseUi_ ? "日落海岛 · 存档 / 分区流式 / 实机调优 (E12-E15)"
                       : "SUNSET HARBOR · SAVES / STREAMING / POLISH (E12-E15)",
            18.5f, {1.0f, 0.90f, 0.56f, 1.0f});
        hdr.style.centerText = true;
        menu.AddChild(std::move(hdr));

        const auto fs = font.GetStats();
        const auto pc = GetPipelineCacheReport();
        const auto fp = GetFramePacer().GetStats();
        const auto drs = GetRenderer() ? GetRenderer()->GetDrsTelemetry()
                                       : renderer::SceneRenderer::DrsTelemetry{};
        const auto wp = GetWorldPartition().GetStats();
        const auto paks = GetVfs().GetMountedPaks();
        const uint64_t rssMb = ReadProcessRssKb() / 1024u;

        char statBuf[200];
        if (chineseUi_) {
            std::snprintf(statBuf, sizeof(statBuf),
                          "缓存:%s | DRS:%s(%d%%) %uHz | 分区:%u/%u(HLOD %u) | %s | %lluMB",
                          pc.StateLabel(), drs.enabled ? "开" : "关",
                          static_cast<int>(drs.currentScale * 100.0f + 0.5f),
                          fp.targetRefreshHz, wp.loadedCells, wp.totalCells, wp.hlodProxyCells,
                          paks.empty() ? "散文件" : "PAK",
                          static_cast<unsigned long long>(rssMb));
        } else {
            std::snprintf(statBuf, sizeof(statBuf),
                          "PC:%s | DRS:%s(%d%%) %uHz | WP:%u/%u(HLOD %u) | %s | %lluMB | SDF:%u",
                          pc.StateLabel(), drs.enabled ? "ON" : "OFF",
                          static_cast<int>(drs.currentScale * 100.0f + 0.5f),
                          fp.targetRefreshHz, wp.loadedCells, wp.totalCells, wp.hlodProxyCells,
                          paks.empty() ? "LOOSE" : "XTPAK",
                          static_cast<unsigned long long>(rssMb), fs.activeGlyphs);
        }
        menu.AddChild(ui::UiCanvas::MakeLabel("menu_sdf_stat", statBuf, 13.5f,
                                              {0.62f, 0.92f, 0.96f, 1.0f}));

        menu.AddChild(ui::UiCanvas::MakeButton(
            "menu_resume", chineseUi_ ? "继续探索  (RESUME)" : "RESUME EXPLORATION", 15.5f,
            {0.14f, 0.36f, 0.44f, 0.95f}));

        // E15: Multi-Slot Atomic Save / Load (Slot 0 AutoSave + Slots 1..3 Manual)
        const auto& slots = GetSaveGame().GetCachedSlots();
        auto slotRow = ui::UiCanvas::MakePanel("menu_save_slots", ui::FlexDirection::Row,
                                               {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 6.0f);
        slotRow.style.borderWidth = 0.0f;
        for (uint32_t s = 0u; s < streaming::SaveGameManager::kSlotCount; ++s) {
            const bool sel = (selectedSaveSlot_ == s);
            const bool hasValid = slots[s].exists && slots[s].valid;
            char sLbl[48];
            if (s == 0u) {
                std::snprintf(sLbl, sizeof(sLbl), "%s%s",
                              chineseUi_ ? "自动" : "AUTO", hasValid ? " *" : "");
            } else {
                std::snprintf(sLbl, sizeof(sLbl), "%s%u%s",
                              chineseUi_ ? "槽" : "S", s, hasValid ? " *" : "");
            }
            const ui::UiColor bg = sel ? ui::UiColor{0.52f, 0.36f, 0.14f, 0.96f}
                                       : (hasValid ? ui::UiColor{0.16f, 0.28f, 0.38f, 0.94f}
                                                   : ui::UiColor{0.12f, 0.16f, 0.24f, 0.90f});
            auto btnS = ui::UiCanvas::MakeButton("menu_slot_" + std::to_string(s), sLbl, 14.0f,
                                                 bg);
            btnS.style.flexGrow = 1.0f;
            slotRow.AddChild(std::move(btnS));
        }
        menu.AddChild(std::move(slotRow));

        const auto& curMeta = slots[selectedSaveSlot_];
        char slotInfo[192];
        if (curMeta.exists && curMeta.valid) {
            if (chineseUi_) {
                std::snprintf(slotInfo, sizeof(slotInfo),
                              "槽位%u: %s | 信标 %u/%u | %s | %.1fKB",
                              selectedSaveSlot_, curMeta.timestampIso.c_str(),
                              curMeta.collectedBeacons, curMeta.totalBeacons,
                              curMeta.weatherName.c_str(),
                              static_cast<double>(curMeta.fileBytes) / 1024.0);
            } else {
                std::snprintf(slotInfo, sizeof(slotInfo),
                              "Slot %u: %s | Beacons %u/%u | %s | %.1fKB",
                              selectedSaveSlot_, curMeta.timestampIso.c_str(),
                              curMeta.collectedBeacons, curMeta.totalBeacons,
                              curMeta.weatherName.c_str(),
                              static_cast<double>(curMeta.fileBytes) / 1024.0);
            }
        } else if (curMeta.exists && !curMeta.valid) {
            std::snprintf(slotInfo, sizeof(slotInfo),
                          chineseUi_ ? "槽位%u: 存档校验失败 (CRC32损坏)"
                                     : "Slot %u: CORRUPT SAVE (CRC32 FAILED)",
                          selectedSaveSlot_);
        } else {
            std::snprintf(slotInfo, sizeof(slotInfo),
                          chineseUi_ ? "槽位%u: 空槽位 (点击下方原子存档)"
                                     : "Slot %u: EMPTY (click Save below)",
                          selectedSaveSlot_);
        }
        menu.AddChild(ui::UiCanvas::MakeLabel(
            "menu_slot_info", slotInfo, 13.5f,
            (curMeta.exists && !curMeta.valid) ? ui::UiColor{0.98f, 0.45f, 0.38f, 1.0f}
                                               : ui::UiColor{0.92f, 0.88f, 0.70f, 1.0f}));

        auto saveActRow = ui::UiCanvas::MakePanel("menu_save_act", ui::FlexDirection::Row,
                                                  {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
        saveActRow.style.borderWidth = 0.0f;
        auto bSave = ui::UiCanvas::MakeButton(
            "menu_save_slot", chineseUi_ ? "原子存档  (SAVE)" : "ATOMIC SAVE", 14.5f,
            {0.18f, 0.40f, 0.26f, 0.95f});
        bSave.style.flexGrow = 1.0f;
        auto bLoad = ui::UiCanvas::MakeButton(
            "menu_load_slot", chineseUi_ ? "读取存档  (LOAD)" : "LOAD SLOT", 14.5f,
            {0.26f, 0.30f, 0.46f, 0.95f});
        bLoad.style.flexGrow = 1.0f;
        saveActRow.AddChild(std::move(bSave));
        saveActRow.AddChild(std::move(bLoad));
        menu.AddChild(std::move(saveActRow));

        auto e13Row = ui::UiCanvas::MakePanel("menu_e13_row", ui::FlexDirection::Row,
                                              {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
        e13Row.style.borderWidth = 0.0f;
        char hzLabel[64];
        std::snprintf(hzLabel, sizeof(hzLabel),
                      chineseUi_ ? "帧率: %uHz" : "PACING: %uHz", fp.targetRefreshHz);
        auto bHz = ui::UiCanvas::MakeButton("menu_cycle_hz", hzLabel, 14.5f,
                                            {0.18f, 0.30f, 0.44f, 0.95f});
        bHz.style.flexGrow = 1.0f;
        auto bDrs = ui::UiCanvas::MakeButton(
            "menu_toggle_drs",
            chineseUi_ ? (drs.enabled ? "DRS: 开启" : "DRS: 关闭")
                       : (drs.enabled ? "DRS: ON" : "DRS: OFF"),
            14.5f,
            drs.enabled ? ui::UiColor{0.16f, 0.38f, 0.30f, 0.95f}
                        : ui::UiColor{0.24f, 0.24f, 0.32f, 0.95f});
        bDrs.style.flexGrow = 1.0f;
        e13Row.AddChild(std::move(bHz));
        e13Row.AddChild(std::move(bDrs));
        menu.AddChild(std::move(e13Row));

        auto prefabRow = ui::UiCanvas::MakePanel("menu_prefab_row", ui::FlexDirection::Row,
                                                 {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
        prefabRow.style.borderWidth = 0.0f;
        auto bLantern = ui::UiCanvas::MakeButton(
            "menu_spawn_lantern", chineseUi_ ? "+港口灯笼" : "+LANTERN", 14.5f,
            {0.20f, 0.36f, 0.24f, 0.95f});
        bLantern.style.flexGrow = 1.0f;
        auto bSync = ui::UiCanvas::MakeButton(
            "menu_sync_proto", chineseUi_ ? "同步灯笼原型" : "SYNC PROTOTYPE", 14.5f,
            {0.30f, 0.26f, 0.42f, 0.95f});
        bSync.style.flexGrow = 1.0f;
        prefabRow.AddChild(std::move(bLantern));
        prefabRow.AddChild(std::move(bSync));
        menu.AddChild(std::move(prefabRow));

        // E18 / M28: 128-Lantern ReSTIR DI Night Festival + Zero-Dependency LAN Multiplayer Host
        auto e18Row = ui::UiCanvas::MakePanel("menu_e18_row", ui::FlexDirection::Row,
                                              {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
        e18Row.style.borderWidth = 0.0f;
        auto bFest = ui::UiCanvas::MakeButton(
            "menu_lantern_festival",
            chineseUi_
                ? (lanternFestivalActive_ ? "百灯港夜: 开启" : "百灯港夜 (M28)")
                : (lanternFestivalActive_ ? "128 LANTERNS: ON" : "128 LANTERNS (M28)"),
            14.5f,
            lanternFestivalActive_ ? ui::UiColor{0.58f, 0.36f, 0.10f, 0.96f}
                                   : ui::UiColor{0.26f, 0.24f, 0.36f, 0.95f});
        bFest.style.flexGrow = 1.0f;
        const auto netSt = GetNetSession().GetStats();
        char lanLbl[64]{};
        if (netSt.role == net::NetRole::Host) {
            std::snprintf(lanLbl, sizeof(lanLbl),
                          chineseUi_ ? "联机房主 (%u人)" : "LAN HOST (%uP)",
                          netSt.connectedPeerCount + 1u);
        } else {
            std::snprintf(lanLbl, sizeof(lanLbl), "%s",
                          chineseUi_ ? "局域网开房 :7777" : "LAN HOST :7777");
        }
        auto bLan = ui::UiCanvas::MakeButton(
            "menu_lan_host", lanLbl, 14.5f,
            netSt.role == net::NetRole::Host ? ui::UiColor{0.14f, 0.44f, 0.32f, 0.96f}
                                             : ui::UiColor{0.20f, 0.28f, 0.42f, 0.95f});
        bLan.style.flexGrow = 1.0f;
        e18Row.AddChild(std::move(bFest));
        e18Row.AddChild(std::move(bLan));
        menu.AddChild(std::move(e18Row));

        auto bottomRow = ui::UiCanvas::MakePanel("menu_bottom_row", ui::FlexDirection::Row,
                                                 {0.0f, 0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 8.0f);
        bottomRow.style.borderWidth = 0.0f;
        auto bImm = ui::UiCanvas::MakeButton(
            "menu_immersive", chineseUi_ ? "沉浸模式" : "CLEAN VIEW", 14.5f,
            {0.14f, 0.30f, 0.36f, 0.95f});
        bImm.style.flexGrow = 1.0f;
        auto bLang = ui::UiCanvas::MakeButton(
            "menu_toggle_lang", chineseUi_ ? "语言: EN" : "LANG: 中文", 14.5f,
            {0.18f, 0.24f, 0.36f, 0.95f});
        bLang.style.flexGrow = 1.0f;
        bottomRow.AddChild(std::move(bImm));
        bottomRow.AddChild(std::move(bLang));
        menu.AddChild(std::move(bottomRow));

        bool menuCap = false;
        ui::UiCanvas::EvaluateAndEmit(menu, font, viewportW, viewportH, safe, pointer,
                                      outOverlayVerts, &clicked, &menuCap);
        captured = captured || menuCap;
    }

    for (const auto& cid : clicked) {
        if (cid == "btn_lang" || cid == "menu_toggle_lang") {
            chineseUi_ = !chineseUi_;
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "btn_talk_warden") {
            if (GetDialogue().IsOpen()) {
                GetDialogue().Close();
            } else {
                pauseMenuOpen_ = false;
                OpenWardenDialogue(world);
            }
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "btn_pause_menu" || cid == "menu_resume") {
            pauseMenuOpen_ = !pauseMenuOpen_;
            if (pauseMenuOpen_) {
                (void)GetSaveGame().InspectAllSlots(GetVfs());
            }
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_slot_0") {
            selectedSaveSlot_ = 0u;
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_slot_1") {
            selectedSaveSlot_ = 1u;
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_slot_2") {
            selectedSaveSlot_ = 2u;
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_slot_3") {
            selectedSaveSlot_ = 3u;
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_save_slot") {
            SaveGameToSlot(world, selectedSaveSlot_, false);
        } else if (cid == "menu_load_slot") {
            LoadGameFromSlot(world, selectedSaveSlot_);
        } else if (cid == "btn_immersive" || cid == "menu_immersive") {
            pauseMenuOpen_ = false;
            ToggleImmersiveHud();
        } else if (cid == "menu_cycle_hz") {
            const uint32_t nextHz = GetFramePacer().CycleRefreshHz();
            SetTargetRefreshHz(nextHz);
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_toggle_drs") {
            if (auto* r = GetRenderer()) {
                const bool nextDrs = !r->GetDrsTelemetry().enabled;
                r->SetDynamicResolutionEnabled(nextDrs);
                r->SetDrsBudget(GetFramePacer().GetRecommendedDrsBudgetMs(), 0.70f);
                (void)TriggerHaptic(HapticPattern::LightTap);
            }
        } else if (cid == "btn_prefab_spawn" || cid == "menu_spawn_lantern") {
            SpawnHarborLanternPrefab(world);
        } else if (cid == "menu_sync_proto") {
            SyncHarborLanternPrototype(world);
        } else if (cid == "menu_lantern_festival") {
            ToggleLanternFestival(world);
            (void)TriggerHaptic(HapticPattern::LightTap);
        } else if (cid == "menu_lan_host") {
            ToggleLanHost(world);
            (void)TriggerHaptic(HapticPattern::LightTap);
        }
    }
    return captured;
}


void HarborGame::OnBuildUi(World& world, renderer::ui::DebugUiContext& ui,
               renderer::SceneRenderer& renderer,
               const BridgeSyncStats& stats) {
    const auto rStats = renderer.GetLastFrameStats();
    const auto aStats = GetAssets().GetStats();
    if (ui.BeginPanel("e1_world", "XTENGINE E2 WORLD", 14.0f, 266.0f, 344.0f, 444.0f)) {
        char line[128];
        std::snprintf(line, sizeof(line), "ECS ENTITIES: %u  (SLOTS %u/%u)",
                      world.GetAliveEntityCount(), stats.activeMeshInstances,
                      stats.poolCapacity);
        ui.Label(line, {0.55f, 0.95f, 0.88f, 1.0f});

        std::snprintf(line, sizeof(line), "ASSETS: %u/%u RDY | %.0fKB GPU | HR:%llu",
                      aStats.readyCount, aStats.totalRegistered,
                      static_cast<double>(aStats.totalGpuMeshBytes) / 1024.0,
                      static_cast<unsigned long long>(aStats.hotReloadCount));
        ui.Label(line, {0.72f, 0.96f, 0.68f, 1.0f});

        std::snprintf(line, sizeof(line), "LIGHTS: %u  WORKERS: %u  GPU: %.2fms",
                      stats.activeLights, GetJobs().GetWorkerCount(), rStats.gpuTotalMs);
        ui.Label(line, {0.82f, 0.88f, 0.96f, 1.0f});

        ui.Separator();

        if (ui.Section("sec_ecs", "ECS & ASYNC GLTF STREAMING", true)) {
            const int spawnAct = ui.ButtonRow2("btn_spawn", "+ SPAWN PROP", true,
                                               "btn_despawn", "- DESPAWN", false);
            if (spawnAct == 1) SpawnDynamicProp(world);
            if (spawnAct == 2) DespawnLastProp(world);

            const int streamAct = ui.ButtonRow2("btn_glb", "+ STREAM GLB", true,
                                                "btn_gc", "GC UNUSED", false);
            if (streamAct == 1) SpawnStreamedGltfProp(world);
            if (streamAct == 2) {
                const uint32_t freed = GetAssets().CollectUnused(&renderer);
                char buf[64];
                std::snprintf(buf, sizeof(buf), "ASSET GC FREED %u ENTRY", freed);
                ui.ShowToast(buf, 2.0f, false);
            }

            const int ioAct = ui.ButtonRow2("btn_save", "SAVE SCENE.JSON", false,
                                            "btn_load", "RELOAD JSON", false);
            if (ioAct == 1) SaveSceneToVfs(world);
            if (ioAct == 2) LoadSceneFromVfs(world);
        }

        if (ui.Section("sec_env", "ENVIRONMENT & LIGHTING", true)) {
            if (auto* atmo = world.TryGet<AtmosphereComponent>(atmosphereEntity_)) {
                const int mood = ui.ButtonRow2("btn_sunset", "GOLDEN SUNSET",
                                               atmo->sunElevationDeg < 15.0f,
                                               "btn_noon", "BRIGHT NOON",
                                               atmo->sunElevationDeg >= 15.0f);
                if (mood == 1) {
                    atmo->sunAzimuthDeg = 180.0f;
                    atmo->sunElevationDeg = 7.5f;
                    atmo->cloudCoverage = 0.56f;
                    atmo->dirty = true;
                    ui.ShowToast("MOOD: GOLDEN SUNSET", 1.8f);
                } else if (mood == 2) {
                    atmo->sunAzimuthDeg = 140.0f;
                    atmo->sunElevationDeg = 46.0f;
                    atmo->cloudCoverage = 0.44f;
                    atmo->dirty = true;
                    ui.ShowToast("MOOD: BRIGHT NOON", 1.8f);
                }
                if (ui.SliderFloat("s_sun_el", "SUN ELEV", &atmo->sunElevationDeg, -4.0f,
                                   65.0f, "%.1f")) {
                    atmo->dirty = true;
                }
                if (ui.SliderFloat("s_clouds", "CLOUDS", &atmo->cloudCoverage, 0.15f, 0.85f,
                                   "%.2f")) {
                    atmo->dirty = true;
                }
            }
            if (auto* oc = world.TryGet<OceanComponent>(oceanEntity_)) {
                if (ui.SliderFloat("s_wind", "OCEAN WIND", &oc->windSpeed, 3.0f, 26.0f,
                                   "%.1f")) {
                    oc->dirty = true;
                }
                if (ui.SliderFloat("s_chop", "CHOPPINESS", &oc->choppiness, 0.2f, 2.2f,
                                   "%.2f")) {
                    oc->dirty = true;
                }
            }
            if (auto* tc = world.TryGet<TerrainComponent>(terrainEntity_)) {
                if (ui.Checkbox("chk_terr", "ISLAND TERRAIN (E10)", &tc->enabled)) {
                    tc->dirty = true;
                }
                if (tc->enabled) {
                    ui.SliderFloat("s_fol", "GRASS FOLIAGE", &tc->foliageDensity, 0.0f, 1.0f,
                                   "%.2f");
                }
            }
        }

        if (ui.Section("sec_view", "PIPELINE & CAMERA", true)) {
            ui.Checkbox("chk_orbit", "AUTO-ORBIT CAMERA", &orbitCamera);
            bool visOn = renderer.IsVisBufferActive();
            if (ui.Checkbox("chk_visbuf", "VISIBILITY BUFFER", &visOn)) {
                (void)renderer.SetVisBufferEnabled(visOn);
            }
            const int viewStep = ui.CycleSelector(
                "cyc_view", "DEBUG VIEW",
                renderer::DebugViewModeName(renderer.GetDebugViewMode()));
            if (viewStep > 0) {
                renderer.CycleDebugViewMode();
            } else if (viewStep < 0) {
                const uint32_t cur = static_cast<uint32_t>(renderer.GetDebugViewMode());
                const uint32_t cnt = static_cast<uint32_t>(renderer::DebugViewMode::Count);
                renderer.SetDebugViewMode(
                    static_cast<renderer::DebugViewMode>((cur + cnt - 1u) % cnt));
            }
        }
    }
    ui.EndPanel();
}

}  // namespace sunset_harbor
