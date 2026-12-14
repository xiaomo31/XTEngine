#include "engine/streaming/save_game.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <vector>

#include "engine/core/pak_format.h"

namespace engine::streaming {

namespace {

constexpr char kSaveMagic[8] = {'X', 'T', 'S', 'A', 'V', 'E', '0', '1'};
constexpr uint32_t kSaveVersion = 1u;
constexpr uint32_t kFlagCompressed = 1u;
constexpr size_t kSaveHeaderSize = 32u;

std::string CurrentTimestampIso() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
#if defined(_WIN32)
    localtime_s(&tmBuf, &tt);
#else
    localtime_r(&tt, &tmBuf);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", tmBuf.tm_year + 1900,
                  tmBuf.tm_mon + 1, tmBuf.tm_mday, tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
    return buf;
}

std::string EscapeJsonStr(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (const char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string SerializeMetadataJson(const SaveSlotMetadata& m) {
    std::ostringstream os;
    os << "{";
    os << "\"slotIndex\":" << m.slotIndex << ",";
    os << "\"isAutoSave\":" << (m.isAutoSave ? "true" : "false") << ",";
    os << "\"displayName\":\"" << EscapeJsonStr(m.displayName) << "\",";
    os << "\"timestampIso\":\"" << EscapeJsonStr(m.timestampIso) << "\",";
    os << "\"weatherName\":\"" << EscapeJsonStr(m.weatherName) << "\",";
    os << "\"weatherPreset\":" << m.weatherPreset << ",";
    os << "\"collectedBeacons\":" << m.collectedBeacons << ",";
    os << "\"totalBeacons\":" << m.totalBeacons << ",";
    os << "\"entityCount\":" << m.entityCount << ",";
    os << "\"playTimeSeconds\":" << m.playTimeSeconds << ",";
    os << "\"playerPos\":[" << m.playerPosition.x << "," << m.playerPosition.y << ","
       << m.playerPosition.z << "],";
    os << "\"sailingBoat\":" << (m.sailingBoat ? "true" : "false");
    os << "}";
    return os.str();
}

bool ExtractJsonString(std::string_view json, std::string_view key, std::string& outVal) {
    const std::string needle = "\"" + std::string(key) + "\":\"";
    const size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    size_t i = pos + needle.size();
    std::string res;
    while (i < json.size()) {
        const char c = json[i++];
        if (c == '\\' && i < json.size()) {
            const char esc = json[i++];
            switch (esc) {
                case 'n': res.push_back('\n'); break;
                case 'r': res.push_back('\r'); break;
                case 't': res.push_back('\t'); break;
                default: res.push_back(esc); break;
            }
        } else if (c == '"') {
            outVal = std::move(res);
            return true;
        } else {
            res.push_back(c);
        }
    }
    return false;
}

bool ExtractJsonNumber(std::string_view json, std::string_view key, double& outVal) {
    const std::string needle = "\"" + std::string(key) + "\":";
    const size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    const size_t start = pos + needle.size();
    if (start >= json.size()) return false;
    const std::string sub(json.substr(start, std::min<size_t>(48u, json.size() - start)));
    char* endPtr = nullptr;
    const double v = std::strtod(sub.c_str(), &endPtr);
    if (endPtr == sub.c_str()) return false;
    outVal = v;
    return true;
}

bool ExtractJsonBool(std::string_view json, std::string_view key, bool& outVal) {
    const std::string needle = "\"" + std::string(key) + "\":";
    const size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    const size_t start = pos + needle.size();
    if (json.substr(start, 4u) == "true") {
        outVal = true;
        return true;
    }
    if (json.substr(start, 5u) == "false") {
        outVal = false;
        return true;
    }
    return false;
}

bool ExtractJsonVec3(std::string_view json, std::string_view key, Vec3& outVal) {
    const std::string needle = "\"" + std::string(key) + "\":[";
    const size_t pos = json.find(needle);
    if (pos == std::string_view::npos) return false;
    const size_t start = pos + needle.size();
    const size_t end = json.find(']', start);
    if (end == std::string_view::npos) return false;
    const std::string sub(json.substr(start, end - start));
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (std::sscanf(sub.c_str(), "%f,%f,%f", &x, &y, &z) == 3) {
        outVal = {x, y, z};
        return true;
    }
    return false;
}

bool ParseMetadataJson(std::string_view json, SaveSlotMetadata& outMeta) {
    if (json.empty() || json.front() != '{' || json.back() != '}') return false;
    double num = 0.0;
    if (ExtractJsonNumber(json, "slotIndex", num)) {
        outMeta.slotIndex = static_cast<uint32_t>(num);
    }
    (void)ExtractJsonBool(json, "isAutoSave", outMeta.isAutoSave);
    (void)ExtractJsonString(json, "displayName", outMeta.displayName);
    (void)ExtractJsonString(json, "timestampIso", outMeta.timestampIso);
    (void)ExtractJsonString(json, "weatherName", outMeta.weatherName);
    if (ExtractJsonNumber(json, "weatherPreset", num)) {
        outMeta.weatherPreset = static_cast<uint32_t>(num);
    }
    if (ExtractJsonNumber(json, "collectedBeacons", num)) {
        outMeta.collectedBeacons = static_cast<uint32_t>(num);
    }
    if (ExtractJsonNumber(json, "totalBeacons", num)) {
        outMeta.totalBeacons = static_cast<uint32_t>(num);
    }
    if (ExtractJsonNumber(json, "entityCount", num)) {
        outMeta.entityCount = static_cast<uint32_t>(num);
    }
    if (ExtractJsonNumber(json, "playTimeSeconds", num)) {
        outMeta.playTimeSeconds = static_cast<float>(num);
    }
    (void)ExtractJsonVec3(json, "playerPos", outMeta.playerPosition);
    (void)ExtractJsonBool(json, "sailingBoat", outMeta.sailingBoat);
    return true;
}

struct DecodedEnvelopeHeader {
    uint32_t version = 0u;
    uint32_t flags = 0u;
    uint32_t metadataLen = 0u;
    uint32_t payloadRawLen = 0u;
    uint32_t payloadStoredLen = 0u;
    uint32_t fileCrc32 = 0u;
};

bool VerifyEnvelope(std::span<const uint8_t> bytes, DecodedEnvelopeHeader& outHdr,
                    std::string* outErr) {
    if (bytes.size() < kSaveHeaderSize) {
        if (outErr) *outErr = "Save file too small for XTSAVE01 header";
        return false;
    }
    if (std::memcmp(bytes.data(), kSaveMagic, 8u) != 0) {
        if (outErr) *outErr = "Invalid save file magic (expected XTSAVE01)";
        return false;
    }
    outHdr.version = pak_fmt::ReadU32LE(bytes.data() + 8u);
    outHdr.flags = pak_fmt::ReadU32LE(bytes.data() + 12u);
    outHdr.metadataLen = pak_fmt::ReadU32LE(bytes.data() + 16u);
    outHdr.payloadRawLen = pak_fmt::ReadU32LE(bytes.data() + 20u);
    outHdr.payloadStoredLen = pak_fmt::ReadU32LE(bytes.data() + 24u);
    outHdr.fileCrc32 = pak_fmt::ReadU32LE(bytes.data() + 28u);

    if (outHdr.version != kSaveVersion) {
        if (outErr) *outErr = "Unsupported save format version";
        return false;
    }
    const uint64_t expectedTotal = static_cast<uint64_t>(kSaveHeaderSize) + outHdr.metadataLen +
                                   outHdr.payloadStoredLen;
    if (expectedTotal != bytes.size()) {
        if (outErr) *outErr = "Truncated or mismatched save file length";
        return false;
    }

    // Verify full-file CRC32 covering header[0..28) + metadata + stored payload
    uint32_t crc = pak_fmt::UpdateCrc32(0u, bytes.subspan(0u, 28u));
    crc = pak_fmt::UpdateCrc32(crc, bytes.subspan(kSaveHeaderSize));
    if (crc != outHdr.fileCrc32) {
        if (outErr) *outErr = "CRC32 checksum mismatch (corrupt save file)";
        return false;
    }
    return true;
}

}  // namespace

std::string SaveGameManager::SlotVfsPath(uint32_t slotIndex) {
    return "user://saves/slot_" + std::to_string(slotIndex) + ".xtsave";
}

bool SaveGameManager::SaveSlot(const Vfs& vfs, uint32_t slotIndex, const ecs::World& world,
                               SaveSlotMetadata meta, std::string_view gameplayStateJson,
                               const WorldPartitionSystem* partition, std::string* outErr) {
    if (slotIndex >= kSlotCount) {
        if (outErr) *outErr = "Save slot index out of range (0..3)";
        return false;
    }

    const std::unordered_set<uint64_t>* excludePtr =
        (partition && !partition->GetManagedEntityIds().empty()) ? &partition->GetManagedEntityIds()
                                                                 : nullptr;
    const std::string sceneJson = world.SerializeSceneJson(excludePtr);

    meta.slotIndex = slotIndex;
    meta.exists = true;
    meta.valid = true;
    meta.isAutoSave = (slotIndex == kAutoSaveSlot);
    if (meta.displayName.empty()) {
        meta.displayName =
            meta.isAutoSave ? "AutoSave" : ("Slot " + std::to_string(slotIndex));
    }
    if (meta.timestampIso.empty()) {
        meta.timestampIso = CurrentTimestampIso();
    }
    const uint32_t excludedCount =
        excludePtr ? static_cast<uint32_t>(excludePtr->size()) : 0u;
    const uint32_t totalAlive = world.GetAliveEntityCount();
    meta.entityCount = (totalAlive >= excludedCount) ? (totalAlive - excludedCount) : totalAlive;
    meta.errorMessage.clear();

    const std::string metaJson = SerializeMetadataJson(meta);

    // Pack raw payload: [u32 sceneLen][sceneJson][u32 gameplayLen][gameplayJson]
    std::vector<uint8_t> rawPayload;
    rawPayload.resize(8u + sceneJson.size() + gameplayStateJson.size());
    pak_fmt::WriteU32LE(rawPayload.data(), static_cast<uint32_t>(sceneJson.size()));
    if (!sceneJson.empty()) {
        std::memcpy(rawPayload.data() + 4u, sceneJson.data(), sceneJson.size());
    }
    pak_fmt::WriteU32LE(rawPayload.data() + 4u + sceneJson.size(),
                        static_cast<uint32_t>(gameplayStateJson.size()));
    if (!gameplayStateJson.empty()) {
        std::memcpy(rawPayload.data() + 8u + sceneJson.size(), gameplayStateJson.data(),
                    gameplayStateJson.size());
    }

    uint32_t flags = 0u;
    std::vector<uint8_t> compBuf;
    std::span<const uint8_t> storedPayload(rawPayload.data(), rawPayload.size());
    if (rawPayload.size() >= 64u && pak_fmt::CompressFastLz(rawPayload, compBuf) &&
        compBuf.size() + 8u < rawPayload.size()) {
        flags |= kFlagCompressed;
        storedPayload = std::span<const uint8_t>(compBuf.data(), compBuf.size());
    }

    std::vector<uint8_t> envelope;
    envelope.resize(kSaveHeaderSize + metaJson.size() + storedPayload.size());
    std::memcpy(envelope.data(), kSaveMagic, 8u);
    pak_fmt::WriteU32LE(envelope.data() + 8u, kSaveVersion);
    pak_fmt::WriteU32LE(envelope.data() + 12u, flags);
    pak_fmt::WriteU32LE(envelope.data() + 16u, static_cast<uint32_t>(metaJson.size()));
    pak_fmt::WriteU32LE(envelope.data() + 20u, static_cast<uint32_t>(rawPayload.size()));
    pak_fmt::WriteU32LE(envelope.data() + 24u, static_cast<uint32_t>(storedPayload.size()));

    if (!metaJson.empty()) {
        std::memcpy(envelope.data() + kSaveHeaderSize, metaJson.data(), metaJson.size());
    }
    if (!storedPayload.empty()) {
        std::memcpy(envelope.data() + kSaveHeaderSize + metaJson.size(), storedPayload.data(),
                    storedPayload.size());
    }

    uint32_t crc = pak_fmt::UpdateCrc32(0u, std::span<const uint8_t>(envelope.data(), 28u));
    crc = pak_fmt::UpdateCrc32(
        crc, std::span<const uint8_t>(envelope.data() + kSaveHeaderSize,
                                      envelope.size() - kSaveHeaderSize));
    pak_fmt::WriteU32LE(envelope.data() + 28u, crc);

    if (!vfs.WriteBinaryAtomic(SlotVfsPath(slotIndex), envelope, outErr)) {
        return false;
    }

    meta.fileBytes = envelope.size();
    cachedSlots_[slotIndex] = meta;
    return true;
}

bool SaveGameManager::LoadSlot(const Vfs& vfs, uint32_t slotIndex, ecs::World& world,
                               SaveSlotMetadata* outMeta, std::string* outGameplayStateJson,
                               std::string* outErr) {
    if (slotIndex >= kSlotCount) {
        if (outErr) *outErr = "Save slot index out of range (0..3)";
        return false;
    }

    std::vector<uint8_t> bytes;
    const std::string vfsPath = SlotVfsPath(slotIndex);
    if (!vfs.ReadBinary(vfsPath, bytes)) {
        if (outErr) *outErr = "Save slot file not found: " + vfsPath;
        return false;
    }

    DecodedEnvelopeHeader hdr{};
    if (!VerifyEnvelope(bytes, hdr, outErr)) {
        return false;
    }

    SaveSlotMetadata meta{};
    meta.slotIndex = slotIndex;
    meta.exists = true;
    meta.isAutoSave = (slotIndex == kAutoSaveSlot);
    meta.fileBytes = bytes.size();
    const std::string_view metaView(
        reinterpret_cast<const char*>(bytes.data() + kSaveHeaderSize), hdr.metadataLen);
    if (!ParseMetadataJson(metaView, meta)) {
        if (outErr) *outErr = "Corrupt save metadata JSON";
        return false;
    }

    std::vector<uint8_t> rawPayload;
    const std::span<const uint8_t> storedSpan(
        bytes.data() + kSaveHeaderSize + hdr.metadataLen, hdr.payloadStoredLen);
    if ((hdr.flags & kFlagCompressed) != 0u) {
        if (!pak_fmt::DecompressFastLz(storedSpan, hdr.payloadRawLen, rawPayload)) {
            if (outErr) *outErr = "Failed to decompress save payload";
            return false;
        }
    } else {
        if (hdr.payloadStoredLen != hdr.payloadRawLen) {
            if (outErr) *outErr = "Uncompressed payload size mismatch";
            return false;
        }
        rawPayload.assign(storedSpan.begin(), storedSpan.end());
    }

    if (rawPayload.size() < 8u) {
        if (outErr) *outErr = "Truncated save payload header";
        return false;
    }
    const uint32_t sceneLen = pak_fmt::ReadU32LE(rawPayload.data());
    if (4ull + sceneLen + 4ull > rawPayload.size()) {
        if (outErr) *outErr = "Corrupt scene JSON length in save payload";
        return false;
    }
    const uint32_t gameplayLen = pak_fmt::ReadU32LE(rawPayload.data() + 4u + sceneLen);
    if (8ull + sceneLen + gameplayLen != rawPayload.size()) {
        if (outErr) *outErr = "Corrupt gameplay state length in save payload";
        return false;
    }

    const std::string_view sceneView(
        reinterpret_cast<const char*>(rawPayload.data() + 4u), sceneLen);
    const std::string_view gameplayView(
        reinterpret_cast<const char*>(rawPayload.data() + 8u + sceneLen), gameplayLen);

    // Transactional staging parse: validate scene JSON completely BEFORE touching live world!
    {
        ecs::World stagingWorld;
        std::string parseErr;
        if (!stagingWorld.DeserializeSceneJson(sceneView, &parseErr)) {
            if (outErr) *outErr = "Invalid scene JSON in save file: " + parseErr;
            return false;
        }
    }

    if (!world.DeserializeSceneJson(sceneView, outErr)) {
        return false;
    }

    meta.valid = true;
    cachedSlots_[slotIndex] = meta;
    if (outMeta) *outMeta = meta;
    if (outGameplayStateJson) outGameplayStateJson->assign(gameplayView);
    return true;
}

SaveSlotMetadata SaveGameManager::InspectSlot(const Vfs& vfs, uint32_t slotIndex) const {
    SaveSlotMetadata meta{};
    meta.slotIndex = slotIndex;
    meta.isAutoSave = (slotIndex == kAutoSaveSlot);
    meta.displayName = meta.isAutoSave ? "AutoSave" : ("Slot " + std::to_string(slotIndex));
    if (slotIndex >= kSlotCount) {
        meta.errorMessage = "Invalid slot index";
        return meta;
    }

    const std::string vfsPath = SlotVfsPath(slotIndex);
    if (!vfs.Exists(vfsPath)) {
        meta.exists = false;
        meta.valid = false;
        return meta;
    }

    meta.exists = true;
    std::vector<uint8_t> bytes;
    if (!vfs.ReadBinary(vfsPath, bytes)) {
        meta.valid = false;
        meta.errorMessage = "Failed to read save file";
        return meta;
    }
    meta.fileBytes = bytes.size();

    DecodedEnvelopeHeader hdr{};
    std::string err;
    if (!VerifyEnvelope(bytes, hdr, &err)) {
        meta.valid = false;
        meta.errorMessage = err;
        return meta;
    }

    const std::string_view metaView(
        reinterpret_cast<const char*>(bytes.data() + kSaveHeaderSize), hdr.metadataLen);
    if (!ParseMetadataJson(metaView, meta)) {
        meta.valid = false;
        meta.errorMessage = "Invalid metadata JSON";
        return meta;
    }
    meta.valid = true;
    return meta;
}

std::array<SaveSlotMetadata, SaveGameManager::kSlotCount> SaveGameManager::InspectAllSlots(
    const Vfs& vfs) {
    for (uint32_t i = 0u; i < kSlotCount; ++i) {
        cachedSlots_[i] = InspectSlot(vfs, i);
    }
    return cachedSlots_;
}

bool SaveGameManager::DeleteSlot(const Vfs& vfs, uint32_t slotIndex) {
    if (slotIndex >= kSlotCount) return false;
    const std::string physical = vfs.ResolvePath(SlotVfsPath(slotIndex));
    std::error_code ec;
    const bool removed = std::filesystem::remove(physical, ec);
    cachedSlots_[slotIndex] = InspectSlot(vfs, slotIndex);
    return removed && !ec;
}

}  // namespace engine::streaming
