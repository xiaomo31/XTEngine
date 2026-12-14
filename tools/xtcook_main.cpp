#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "engine/assets/pak.h"

namespace {

void PrintUsage() {
    std::cout
        << "xtcook — XTEngine E15 Zero-Dependency .xtpak Asset Packer\n"
        << "Usage:\n"
        << "  xtcook pack <input_dir> <output.xtpak> [--prefix <arc_prefix>] [--add <dir> <prefix>] [--no-compress]\n"
        << "  xtcook list <archive.xtpak>\n"
        << "  xtcook verify <archive.xtpak>\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        PrintUsage();
        return 1;
    }

    const std::string_view cmd = argv[1];
    if (cmd == "pack") {
        if (argc < 4) {
            PrintUsage();
            return 1;
        }
        const std::string inputDir = argv[2];
        const std::string outputPak = argv[3];
        std::string prefix;
        bool compress = true;
        std::vector<std::pair<std::string, std::string>> extraDirs;

        for (int i = 4; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--no-compress") {
                compress = false;
            } else if (arg == "--prefix" && i + 1 < argc) {
                prefix = argv[++i];
            } else if (arg == "--add" && i + 2 < argc) {
                std::string d = argv[++i];
                std::string p = argv[++i];
                extraDirs.emplace_back(std::move(d), std::move(p));
            } else {
                std::cerr << "[xtcook] Unknown option: " << arg << "\n";
                return 1;
            }
        }

        engine::assets::PakBuilder builder;
        std::string err;
        if (!builder.AddDirectory(inputDir, prefix, true, &err)) {
            std::cerr << "[xtcook] AddDirectory failed: " << err << "\n";
            return 2;
        }
        for (const auto& [d, p] : extraDirs) {
            if (!builder.AddDirectory(d, p, true, &err)) {
                std::cerr << "[xtcook] AddDirectory(" << d << ") failed: " << err << "\n";
                return 2;
            }
        }

        engine::assets::PakBuildStats stats{};
        if (!builder.BuildToFile(outputPak, compress, &stats, &err)) {
            std::cerr << "[xtcook] BuildToFile failed: " << err << "\n";
            return 3;
        }

        const double ratioPct =
            (stats.totalRawBytes > 0u)
                ? (100.0 * static_cast<double>(stats.totalStoredBytes) /
                   static_cast<double>(stats.totalRawBytes))
                : 100.0;
        std::printf(
            "[xtcook] Packed %u files (%u FastLz-compressed) -> %s | raw=%.1f KB stored=%.1f KB "
            "(%.1f%%) total=%.1f KB\n",
            stats.entryCount, stats.compressedEntryCount, outputPak.c_str(),
            static_cast<double>(stats.totalRawBytes) / 1024.0,
            static_cast<double>(stats.totalStoredBytes) / 1024.0, ratioPct,
            static_cast<double>(stats.archiveTotalBytes) / 1024.0);
        return 0;
    }

    if (cmd == "list") {
        std::vector<engine::assets::PakEntrySummary> entries;
        std::string err;
        if (!engine::assets::PakInspector::ListPakFile(argv[2], entries, &err)) {
            std::cerr << "[xtcook] List failed: " << err << "\n";
            return 2;
        }
        std::printf("Archive %s (%zu entries):\n", argv[2], entries.size());
        for (const auto& e : entries) {
            std::printf("  %-52s raw=%9llu stored=%9llu [%s] crc=0x%08X\n", e.path.c_str(),
                        static_cast<unsigned long long>(e.rawSize),
                        static_cast<unsigned long long>(e.storedSize),
                        e.compressed ? "FastLz" : "Stored", e.rawCrc32);
        }
        return 0;
    }

    if (cmd == "verify") {
        engine::assets::PakVerifyReport report{};
        std::string err;
        const bool ok = engine::assets::PakInspector::VerifyPakFile(argv[2], report, &err);
        if (!ok) {
            std::cerr << "[xtcook] VERIFY FAILED: " << report.firstError << " ("
                      << report.verifiedEntries << "/" << report.entryCount << " ok)\n";
            return 4;
        }
        std::printf("[xtcook] VERIFY OK: %u/%u entries passed CRC32 | raw=%.1f KB stored=%.1f KB\n",
                    report.verifiedEntries, report.entryCount,
                    static_cast<double>(report.totalRawBytes) / 1024.0,
                    static_cast<double>(report.totalStoredBytes) / 1024.0);
        return 0;
    }

    PrintUsage();
    return 1;
}
