#pragma once

#include "ModOptimizer.hpp"

#include <string>
#include <vector>

struct StoreModEntry {
    std::string id;
    std::string title;
    std::string author;
    std::string version;
    std::string description;
    std::string gamebananaUrl;
    std::string zipUrl;
    std::string folderName;
    float sizeMb = 0.0f;
};

class ModStore {
public:
    // URL predefinito del catalogo GitHub (sovrascrivibile creando ux0:data/FNFVita/store_url.txt)
    static constexpr const char* DEFAULT_CATALOG_URL =
        "https://raw.githubusercontent.com/fnf-vita/fnf-vita-mods/main/mods_catalog.json";
    static constexpr const char* CUSTOM_URL_FILE = "ux0:data/FNFVita/store_url.txt";
    static constexpr const char* TEMP_ZIP_PATH   = "ux0:data/FNFVita/temp_mod.zip";

    ModStore();
    ~ModStore();

    bool InitNetwork();
    void ShutdownNetwork();
    bool IsNetworkReady() const { return netReady; }

    std::string GetCatalogUrl() const;

    // Scarica e analizza mods_catalog.json da GitHub
    bool FetchCatalog(std::vector<StoreModEntry>& outEntries,
                      std::string& outError,
                      const ModProgressCallback& onProgress = nullptr);

    // Scarica lo .zip in streaming su disco, estrae in ux0:data/FNFVita/mods/<folderName>/,
    // elimina temp_mod.zip ed esegue ModOptimizer su PNG+XML.
    bool DownloadAndInstallMod(const StoreModEntry& entry,
                               std::string& outError,
                               const ModProgressCallback& onProgress = nullptr);

    // Estrattore ZIP streaming basato su zlib (supporta STORE e DEFLATE, ignora .rar/.7z)
    static bool ExtractZipStreaming(const std::string& zipPath,
                                    const std::string& destDir,
                                    std::string& outError,
                                    const ModProgressCallback& onProgress = nullptr);

private:
    bool netReady = false;
    void* netMem  = nullptr;

    bool HttpGetToBuffer(const std::string& url,
                         std::string& outBody,
                         std::string& outError,
                         const ModProgressCallback& onProgress);

    bool HttpDownloadToFile(const std::string& url,
                            const std::string& destPath,
                            std::string& outError,
                            const ModProgressCallback& onProgress);
};
