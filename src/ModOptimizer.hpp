#pragma once

#include <functional>
#include <string>

class ModManager;

using ModProgressCallback = std::function<void(const std::string& phase, const std::string& status, float progress01)>;

struct ModOptimizeStats {
    int scannedPngs = 0;
    int resizedPngs = 0;
    int updatedXmls = 0;
    int failedFiles = 0;
};

class ModOptimizer {
public:
    // 1024x1024 RGBA8 = 4 MB VRAM max (vs 16 MB a 2048x2048), sicuro per mod pesanti come DDTO++ su PS Vita
    static constexpr int MAX_TEX_DIM = 1024;
    static constexpr const char* MARKER_FILE = ".vita_optimized";
    static constexpr int MARKER_VERSION = 2;

    static bool IsModOptimized(const std::string& modFolderPath);
    static ModOptimizeStats OptimizeModFolder(const std::string& modFolderPath,
                                              const ModProgressCallback& onProgress = nullptr,
                                              bool force = false);
    static void OptimizeEnabledMods(const ModManager& mgr,
                                    const ModProgressCallback& onProgress = nullptr);
};
