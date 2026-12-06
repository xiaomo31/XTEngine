#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace engine {

// E1: Virtual File System (res://, user:// mount points)
class Vfs {
public:
    void Mount(std::string_view schemePrefix, std::string_view physicalRoot);
    void Unmount(std::string_view schemePrefix);

    // Resolves virtual paths ("res://models/a.glb") or passes through physical paths
    std::string ResolvePath(std::string_view virtualPath) const;
    bool Exists(std::string_view virtualPath) const;

    bool ReadText(std::string_view virtualPath, std::string& outText) const;
    bool WriteText(std::string_view virtualPath, std::string_view content) const;
    bool ReadBinary(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const;

private:
    std::unordered_map<std::string, std::string> mounts_;
};

}  // namespace engine
