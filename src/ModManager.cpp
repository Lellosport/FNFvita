#include "ModManager.hpp"

#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include "json.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <unordered_map>

using json = nlohmann::json;

bool ModManager::FileExists(const std::string& path) {
    SceIoStat stat;
    return sceIoGetstat(path.c_str(), &stat) >= 0;
}

void ModManager::Init() {
    sceIoMkdir(BASE_DIR, 0777);
    sceIoMkdir(MODS_DIR, 0777);
    ScanMods();
    LoadConfig();
}

void ModManager::ScanMods() {
    mods.clear();

    SceUID dfd = sceIoDopen(MODS_DIR);
    if (dfd < 0) return;

    SceIoDirent dir;
    while (true) {
        std::memset(&dir, 0, sizeof(dir));
        int res = sceIoDread(dfd, &dir);
        if (res <= 0) break;

        std::string name = dir.d_name;
        if (name == "." || name == ".." || name.empty() || name[0] == '.') continue;

        if (SCE_S_ISDIR(dir.d_stat.st_mode)) {
            ModInfo info;
            info.folderName  = name;
            info.title       = name;
            info.author      = "Unknown";
            info.description = "No description provided.";
            info.enabled     = false;

            ParsePolymodMeta(info);
            mods.push_back(info);
        }
    }
    sceIoDclose(dfd);

    std::sort(mods.begin(), mods.end(), [](const ModInfo& a, const ModInfo& b) {
        return a.title < b.title;
    });
}

void ModManager::ParsePolymodMeta(ModInfo& info) const {
    std::string metaPath = std::string(MODS_DIR) + info.folderName + "/_polymod_meta.json";
    if (!FileExists(metaPath)) return;

    std::ifstream f(metaPath);
    if (!f.is_open()) return;

    try {
        json j;
        f >> j;
        if (j.contains("title") && j["title"].is_string())
            info.title = j["title"].get<std::string>();
        if (j.contains("author") && j["author"].is_string())
            info.author = j["author"].get<std::string>();
        if (j.contains("description") && j["description"].is_string())
            info.description = j["description"].get<std::string>();
    } catch (...) {
        // Mantiene i valori predefiniti se il JSON e' malformato
    }
}

void ModManager::LoadConfig() {
    if (!FileExists(CONFIG_PATH)) return;

    std::ifstream f(CONFIG_PATH);
    if (!f.is_open()) return;

    try {
        json j;
        f >> j;
        multiModEnabled = j.value("multi_mod", false);

        if (j.contains("enabled_mods") && j["enabled_mods"].is_array()) {
            std::vector<std::string> enabledNames = j["enabled_mods"].get<std::vector<std::string>>();
            for (auto& m : mods) {
                m.enabled = (std::find(enabledNames.begin(), enabledNames.end(), m.folderName) != enabledNames.end());
            }
        }

        // Se multi-mod e' disattivato, garantisce al massimo 1 mod attiva
        if (!multiModEnabled) {
            bool foundOne = false;
            for (auto& m : mods) {
                if (m.enabled) {
                    if (foundOne) m.enabled = false;
                    else foundOne = true;
                }
            }
        }
    } catch (...) {
        multiModEnabled = false;
    }
}

void ModManager::SaveConfig() const {
    json j;
    j["multi_mod"] = multiModEnabled;

    std::vector<std::string> enabledNames;
    for (const auto& m : mods) {
        if (m.enabled) enabledNames.push_back(m.folderName);
    }
    j["enabled_mods"] = enabledNames;

    std::ofstream f(CONFIG_PATH);
    if (f.is_open()) {
        f << j.dump(2);
    }
}

void ModManager::ToggleMod(size_t index) {
    if (index >= mods.size()) return;

    if (!multiModEnabled) {
        bool targetWasEnabled = mods[index].enabled;
        for (auto& m : mods) m.enabled = false;
        mods[index].enabled = !targetWasEnabled;
    } else {
        mods[index].enabled = !mods[index].enabled;
    }
    SaveConfig();
}

void ModManager::DisableAllMods() {
    for (auto& m : mods) m.enabled = false;
    SaveConfig();
}

void ModManager::SetMultiMod(bool enabled) {
    multiModEnabled = enabled;
    if (!multiModEnabled) {
        bool keptFirst = false;
        for (auto& m : mods) {
            if (m.enabled) {
                if (keptFirst) m.enabled = false;
                else keptFirst = true;
            }
        }
    }
    SaveConfig();
}

std::string ModManager::GetActiveSummary() const {
    std::vector<std::string> active;
    for (const auto& m : mods) {
        if (m.enabled) active.push_back(m.title);
    }
    if (active.empty()) return "Vanilla (No Mods)";
    if (active.size() == 1) return active[0];
    return std::to_string(active.size()) + " Mods Active (Experimental)";
}

std::string ModManager::NormalizeRelativePath(const std::string& path) const {
    std::string rel = path;
    const std::string prefixes[] = {
        std::string(ASSETS_DIR),
        "ux0:data/FNFVita/assets",
        "app0:/assets/",
        "app0:assets/",
        "assets/"
    };

    for (const auto& p : prefixes) {
        if (rel.rfind(p, 0) == 0) {
            rel = rel.substr(p.size());
            break;
        }
    }

    while (!rel.empty() && rel.front() == '/') {
        rel.erase(rel.begin());
    }
    return rel;
}

std::string ModManager::ResolveAssetPath(const std::string& path) const {
    if (path.empty()) return path;

    bool isApp0Asset = (path.rfind("app0:/assets/", 0) == 0 || path.rfind("app0:assets/", 0) == 0);
    bool isUx0Asset  = (path.rfind(ASSETS_DIR, 0) == 0 || path.rfind("ux0:data/FNFVita/assets", 0) == 0);
    bool isRelative  = (path.find(':') == std::string::npos);

    // Non riscrivere percorsi gia' assoluti fuori da assets/ (es. ux0:data/FNFVita/mods/... o options.json)
    if (!isApp0Asset && !isUx0Asset && !isRelative) {
        return path;
    }

    std::string rel = NormalizeRelativePath(path);

    for (const auto& m : mods) {
        if (!m.enabled) continue;
        std::string modFile = std::string(MODS_DIR) + m.folderName + "/" + rel;
        if (FileExists(modFile)) {
            return modFile;
        }
        std::string modFileAlt = std::string(MODS_DIR) + m.folderName + "/assets/" + rel;
        if (FileExists(modFileAlt)) {
            return modFileAlt;
        }
    }

    if (isApp0Asset) {
        if (FileExists(path)) return path;
        std::string ux0Fallback = std::string(ASSETS_DIR) + rel;
        if (FileExists(ux0Fallback)) return ux0Fallback;
        return path;
    }

    std::string baseUx0 = std::string(ASSETS_DIR) + rel;
    if (FileExists(baseUx0)) return baseUx0;
    std::string baseApp0 = std::string("app0:/assets/") + rel;
    if (FileExists(baseApp0)) return baseApp0;
    return baseUx0;
}

std::vector<std::string> ModManager::ListMergedFiles(const std::string& relDir, const std::string& extension) const {
    std::string cleanDir = NormalizeRelativePath(relDir);
    if (!cleanDir.empty() && cleanDir.back() != '/') cleanDir += '/';

    // Mappa nomeFile -> percorso completo (cosi' una mod puo' sovrascrivere un file base)
    std::unordered_map<std::string, std::string> fileMap;
    std::vector<std::string> order;

    auto scanFolder = [&](const std::string& fullDir) {
        SceUID dfd = sceIoDopen(fullDir.c_str());
        if (dfd < 0) return;

        SceIoDirent dir;
        while (true) {
            std::memset(&dir, 0, sizeof(dir));
            if (sceIoDread(dfd, &dir) <= 0) break;

            std::string name = dir.d_name;
            if (name == "." || name == ".." || SCE_S_ISDIR(dir.d_stat.st_mode)) continue;

            if (!extension.empty()) {
                if (name.size() < extension.size() ||
                    name.compare(name.size() - extension.size(), extension.size(), extension) != 0) {
                    continue;
                }
            }

            if (fileMap.find(name) == fileMap.end()) {
                order.push_back(name);
            }
            fileMap[name] = fullDir + name;
        }
        sceIoDclose(dfd);
    };

    // 1. Scansiona prima assets/ base (app0 e ux0)
    scanFolder(std::string("app0:/assets/") + cleanDir);
    scanFolder(std::string(ASSETS_DIR) + cleanDir);

    // 2. Scansiona le mod attive (sostituiscono eventuali duplicati o aggiungono nuovi file)
    for (const auto& m : mods) {
        if (!m.enabled) continue;
        scanFolder(std::string(MODS_DIR) + m.folderName + "/" + cleanDir);
        scanFolder(std::string(MODS_DIR) + m.folderName + "/assets/" + cleanDir);
    }

    std::vector<std::string> result;
    result.reserve(order.size());
    for (const auto& name : order) {
        result.push_back(fileMap[name]);
    }
    return result;
}