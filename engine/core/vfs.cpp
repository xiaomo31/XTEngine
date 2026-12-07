#include "engine/core/vfs.h"

#include <filesystem>
#include <fstream>

namespace engine {

void Vfs::Mount(std::string_view schemePrefix, std::string_view physicalRoot) {
    std::string key(schemePrefix);
    std::string root(physicalRoot);
    while (!root.empty() && (root.back() == '/' || root.back() == '\\')) {
        root.pop_back();
    }
    mounts_[std::move(key)] = std::move(root);
}

void Vfs::Unmount(std::string_view schemePrefix) {
    mounts_.erase(std::string(schemePrefix));
    externalReaders_.erase(std::string(schemePrefix));
}

void Vfs::SetExternalReader(std::string_view schemePrefix, ExternalAssetReader reader) {
    if (reader) {
        externalReaders_[std::string(schemePrefix)] = std::move(reader);
    } else {
        externalReaders_.erase(std::string(schemePrefix));
    }
}

bool Vfs::TryReadExternal(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const {
    for (const auto& [prefix, reader] : externalReaders_) {
        if (reader && virtualPath.size() >= prefix.size() &&
            virtualPath.substr(0, prefix.size()) == prefix) {
            std::string_view rel = virtualPath.substr(prefix.size());
            while (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) {
                rel.remove_prefix(1);
            }
            if (reader(rel, outBytes)) return true;
        }
    }
    return false;
}

std::string Vfs::ResolvePath(std::string_view virtualPath) const {
    for (const auto& [prefix, root] : mounts_) {
        if (virtualPath.size() >= prefix.size() &&
            virtualPath.substr(0, prefix.size()) == prefix) {
            std::string_view rel = virtualPath.substr(prefix.size());
            while (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) {
                rel.remove_prefix(1);
            }
            if (root.empty()) return std::string(rel);
            if (rel.empty()) return root;
            return root + "/" + std::string(rel);
        }
    }
    return std::string(virtualPath);
}

bool Vfs::Exists(std::string_view virtualPath) const {
    const std::string p = ResolvePath(virtualPath);
    if (!p.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) return true;
    }
    std::vector<uint8_t> probe;
    return TryReadExternal(virtualPath, probe);
}

bool Vfs::ReadText(std::string_view virtualPath, std::string& outText) const {
    const std::string p = ResolvePath(virtualPath);
    std::ifstream ifs(p, std::ios::in | std::ios::binary);
    if (ifs.is_open()) {
        outText.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        return ifs.good() || ifs.eof();
    }
    std::vector<uint8_t> raw;
    if (TryReadExternal(virtualPath, raw)) {
        outText.assign(reinterpret_cast<const char*>(raw.data()), raw.size());
        return true;
    }
    return false;
}

bool Vfs::WriteText(std::string_view virtualPath, std::string_view content) const {
    const std::string p = ResolvePath(virtualPath);
    if (p.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(p).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream ofs(p, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    return ofs.good();
}

bool Vfs::ReadBinary(std::string_view virtualPath, std::vector<uint8_t>& outBytes) const {
    const std::string p = ResolvePath(virtualPath);
    std::ifstream ifs(p, std::ios::in | std::ios::binary | std::ios::ate);
    if (ifs.is_open()) {
        const auto sz = ifs.tellg();
        if (sz < 0) return false;
        outBytes.resize(static_cast<size_t>(sz));
        ifs.seekg(0, std::ios::beg);
        if (sz > 0) {
            ifs.read(reinterpret_cast<char*>(outBytes.data()), sz);
        }
        return ifs.good() || ifs.eof();
    }
    return TryReadExternal(virtualPath, outBytes);
}

bool Vfs::WriteBinary(std::string_view virtualPath, std::span<const uint8_t> bytes) const {
    const std::string p = ResolvePath(virtualPath);
    if (p.empty()) return false;
    std::error_code ec;
    const auto parent = std::filesystem::path(p).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream ofs(p, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!ofs.is_open()) return false;
    if (!bytes.empty()) {
        ofs.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
    }
    return ofs.good();
}

}  // namespace engine
