#pragma once

#include <string>
#include <string_view>

#include "engine/renderer/scene_renderer.h"

namespace renderer {

// 零外部依赖渲染预设 JSON 序列化/反序列化（用于调试 UI 一键保存/加载实时参数与资产路径）
std::string SerializeRenderPresetJson(const SceneRendererConfig& cfg);

bool DeserializeRenderPresetJson(std::string_view jsonText, SceneRendererConfig& inOutCfg,
                                 std::string* outError = nullptr);

bool SaveRenderPresetFile(const std::string& filePath, const SceneRendererConfig& cfg,
                          std::string* outError = nullptr);

bool LoadRenderPresetFile(const std::string& filePath, SceneRendererConfig& inOutCfg,
                          std::string* outError = nullptr);

}  // namespace renderer
