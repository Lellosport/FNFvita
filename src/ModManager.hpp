#pragma once

#include <string>
#include <vector>

struct ModInfo {
    std::string folderName;
    std::string title;
    std::string author;
    std::string description;
    bool enabled = false;
};

class ModManager {
public:
    static constexpr const char* BASE_DIR    = "ux0:data/FNFVita/";
    static constexpr const char* ASSETS_DIR  = "ux0:data/FNFVita/assets/";
    static constexpr const char* MODS_DIR    = "ux0:data/FNFVita/mods/";
    static constexpr const char* CONFIG_PATH = "ux0:data/FNFVita/mods_config.json";

    void Init();
    void ScanMods();
    void LoadConfig();
    void SaveConfig() const;

    // Gestione attivazione (Singola Mod di default + Multi-Mod opzionale)
    void ToggleMod(size_t index);
    void DisableAllMods();
    void SetMultiMod(bool enabled);

    bool IsMultiModEnabled() const { return multiModEnabled; }
    const std::vector<ModInfo>& GetMods() const { return mods; }
    std::string GetActiveSummary() const;

    // Virtual File System (VFS)
    // Accetta sia percorsi relativi ("images/boyfriend.png")
    // sia percorsi gia' completi ("ux0:data/FNFVita/assets/images/boyfriend.png")
    std::string ResolveAssetPath(const std::string& path) const;

    // Unisce i file di una cartella tra assets/ base e mod attive (es. "data/weeks", ".json")
    // Se una mod ha un file con lo stesso nome del base, prevale quello della mod.
    std::vector<std::string> ListMergedFiles(const std::string& relDir, const std::string& extension = "") const;

    static bool FileExists(const std::string& path);

private:
    std::vector<ModInfo> mods;
    bool multiModEnabled = false;

    std::string NormalizeRelativePath(const std::string& path) const;
    void ParsePolymodMeta(ModInfo& info) const;
};

extern ModManager g_modManager;