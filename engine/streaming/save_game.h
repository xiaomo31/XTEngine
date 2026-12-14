#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "engine/core/math.h"
#include "engine/core/vfs.h"
#include "engine/ecs/world.h"
#include "engine/streaming/world_partition.h"

namespace engine::streaming {

struct SaveSlotMetadata {
    uint32_t slotIndex = 0u;
    bool exists = false;
    bool valid = false;
    bool isAutoSave = false;
    std::string displayName;
    std::string timestampIso;
    std::string weatherName;
    uint32_t weatherPreset = 0u;
    uint32_t collectedBeacons = 0u;
    uint32_t totalBeacons = 5u;
    uint32_t entityCount = 0u;
    float playTimeSeconds = 0.0f;
    Vec3 playerPosition = {0.0f, 0.0f, 0.0f};
    bool sailingBoat = false;
    uint64_t fileBytes = 0u;
    std::string errorMessage;
};

// E15 (ENG-C-17): Atomic multi-slot SaveGameManager (Slot 0 = AutoSave, Slots 1..3 = Manual).
// Uses XTSAVE01 binary envelope with IEEE CRC32 integrity verification, optional FastLz payload
// compression, two-phase atomic write (.tmp -> flush -> rename), and transactional staging load
// so corrupt files or crashed .tmp files never corrupt live World state or prior valid saves.
class SaveGameManager {
public:
    static constexpr uint32_t kSlotCount = 4u;
    static constexpr uint32_t kAutoSaveSlot = 0u;

    static std::string SlotVfsPath(uint32_t slotIndex);

    bool SaveSlot(const Vfs& vfs, uint32_t slotIndex, const ecs::World& world,
                  SaveSlotMetadata meta, std::string_view gameplayStateJson = {},
                  const WorldPartitionSystem* partition = nullptr, std::string* outErr = nullptr);

    bool LoadSlot(const Vfs& vfs, uint32_t slotIndex, ecs::World& world,
                  SaveSlotMetadata* outMeta = nullptr,
                  std::string* outGameplayStateJson = nullptr, std::string* outErr = nullptr);

    SaveSlotMetadata InspectSlot(const Vfs& vfs, uint32_t slotIndex) const;
    std::array<SaveSlotMetadata, kSlotCount> InspectAllSlots(const Vfs& vfs);
    const std::array<SaveSlotMetadata, kSlotCount>& GetCachedSlots() const noexcept {
        return cachedSlots_;
    }

    bool DeleteSlot(const Vfs& vfs, uint32_t slotIndex);

private:
    std::array<SaveSlotMetadata, kSlotCount> cachedSlots_{};
};

}  // namespace engine::streaming
