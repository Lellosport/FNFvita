#include "ModStore.hpp"
#include "ModManager.hpp"
#include "json.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/libssl.h>
#include <psp2/net/http.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

using json = nlohmann::json;

namespace {
    constexpr size_t NET_MEM_SIZE  = 1 * 1024 * 1024;
    constexpr size_t SSL_MEM_SIZE  = 1 * 1024 * 1024;
    constexpr size_t HTTP_MEM_SIZE = 1 * 1024 * 1024;

    std::string toLowerStr(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    bool endsWithCI(const std::string& s, const std::string& suffix) {
        if (s.size() < suffix.size()) return false;
        return toLowerStr(s.substr(s.size() - suffix.size())) == toLowerStr(suffix);
    }

    std::string sanitizeFolderName(const std::string& raw) {
        std::string out;
        out.reserve(raw.size());
        for (char c : raw) {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == ' ') {
                out.push_back(c);
            } else {
                out.push_back('_');
            }
        }
        while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
        while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
        if (out.empty()) out = "downloaded_mod";
        return out;
    }

    void mkdirRecursive(const std::string& path) {
        if (path.empty()) return;
        size_t pos = 0;
        size_t colon = path.find(':');
        if (colon != std::string::npos) pos = colon + 1;

        while ((pos = path.find('/', pos)) != std::string::npos) {
            std::string sub = path.substr(0, pos);
            if (!sub.empty() && sub.back() != ':') {
                sceIoMkdir(sub.c_str(), 0777);
            }
            ++pos;
        }
        sceIoMkdir(path.c_str(), 0777);
    }

    uint16_t readLE16(const uint8_t* p) {
        return static_cast<uint16_t>(p[0] | (p[1] << 8));
    }

    uint32_t readLE32(const uint8_t* p) {
        return static_cast<uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
    }

    std::string formatBytes(uint64_t bytes) {
        char buf[64];
        if (bytes >= 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        } else if (bytes >= 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
        } else {
            std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        }
        return std::string(buf);
    }

    int sslAllowAllCallback(unsigned int /*verifyErr*/, void* const /*sslCert*/[], int /*certNum*/, void* /*userArg*/) {
        return 0;
    }
}

ModStore::ModStore() = default;

ModStore::~ModStore() {
    ShutdownNetwork();
}

bool ModStore::InitNetwork() {
    if (netReady) return true;

    sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    sceSysmoduleLoadModule(SCE_SYSMODULE_SSL);
    sceSysmoduleLoadModule(SCE_SYSMODULE_HTTP);

    if (sceNetShowNetstat() == static_cast<int>(SCE_NET_ERROR_ENOTINIT)) {
        netMem = std::malloc(NET_MEM_SIZE);
        if (!netMem) return false;
        SceNetInitParam param{};
        param.memory = netMem;
        param.size   = NET_MEM_SIZE;
        param.flags  = 0;
        if (sceNetInit(&param) < 0) {
            std::free(netMem);
            netMem = nullptr;
            return false;
        }
    }

    sceNetCtlInit();
    sceSslInit(SSL_MEM_SIZE);
    sceHttpInit(HTTP_MEM_SIZE);

    netReady = true;
    return true;
}

void ModStore::ShutdownNetwork() {
    if (!netReady) return;

    sceHttpTerm();
    sceSslTerm();
    sceNetCtlTerm();
    if (netMem) {
        sceNetTerm();
        std::free(netMem);
        netMem = nullptr;
    }
    sceSysmoduleUnloadModule(SCE_SYSMODULE_HTTP);
    sceSysmoduleUnloadModule(SCE_SYSMODULE_SSL);
    sceSysmoduleUnloadModule(SCE_SYSMODULE_NET);
    netReady = false;
}

std::string ModStore::GetCatalogUrl() const {
    std::ifstream f(CUSTOM_URL_FILE);
    if (f.is_open()) {
        std::string line;
        if (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
                line.pop_back();
            }
            if (line.rfind("http://", 0) == 0 || line.rfind("https://", 0) == 0) {
                return line;
            }
        }
    }
    return DEFAULT_CATALOG_URL;
}

bool ModStore::HttpGetToBuffer(const std::string& url,
                               std::string& outBody,
                               std::string& outError,
                               const ModProgressCallback& onProgress) {
    outBody.clear();
    if (!InitNetwork()) {
        outError = "Failed to initialize PS Vita network stack.";
        return false;
    }

    int tmpl = sceHttpCreateTemplate("FNFVita-ModStore/1.0", SCE_HTTP_VERSION_1_1, SCE_TRUE);
    if (tmpl < 0) {
        outError = "HTTP template creation failed.";
        return false;
    }
    sceHttpSetAutoRedirect(tmpl, SCE_TRUE);
    sceHttpsDisableOption(SCE_HTTPS_FLAG_SERVER_VERIFY | SCE_HTTPS_FLAG_KNOWN_CA_CHECK);
    sceHttpsSetSslCallback(tmpl, sslAllowAllCallback, nullptr);

    int conn = sceHttpCreateConnectionWithURL(tmpl, url.c_str(), SCE_TRUE);
    if (conn < 0) {
        sceHttpDeleteTemplate(tmpl);
        outError = "Failed to connect to catalog server.";
        return false;
    }

    int req = sceHttpCreateRequestWithURL(conn, SCE_HTTP_METHOD_GET, url.c_str(), 0);
    if (req < 0) {
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Failed to create HTTP request.";
        return false;
    }

    if (onProgress) onProgress("FETCHING CATALOG", "Connecting to GitHub...", 0.15f);

    int ret = sceHttpSendRequest(req, nullptr, 0);
    if (ret < 0) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Network error while fetching catalog (check Wi-Fi).";
        return false;
    }

    int statusCode = 0;
    sceHttpGetStatusCode(req, &statusCode);
    if (statusCode < 200 || statusCode >= 300) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Catalog HTTP error: " + std::to_string(statusCode);
        return false;
    }

    unsigned long long contentLen = 0;
    bool hasLen = (sceHttpGetResponseContentLength(req, &contentLen) >= 0 && contentLen > 0);

    char buf[8192];
    while (true) {
        int r = sceHttpReadData(req, buf, sizeof(buf));
        if (r < 0) {
            sceHttpDeleteRequest(req);
            sceHttpDeleteConnection(conn);
            sceHttpDeleteTemplate(tmpl);
            outError = "Interrupted while reading catalog.";
            return false;
        }
        if (r == 0) break;
        outBody.append(buf, static_cast<size_t>(r));
        if (onProgress) {
            float pct = hasLen ? std::min(1.0f, static_cast<float>(outBody.size()) / static_cast<float>(contentLen)) : 0.6f;
            onProgress("FETCHING CATALOG", "Downloaded " + formatBytes(outBody.size()), pct);
        }
    }

    sceHttpDeleteRequest(req);
    sceHttpDeleteConnection(conn);
    sceHttpDeleteTemplate(tmpl);
    return !outBody.empty();
}

bool ModStore::HttpDownloadToFile(const std::string& url,
                                  const std::string& destPath,
                                  std::string& outError,
                                  const ModProgressCallback& onProgress) {
    if (!InitNetwork()) {
        outError = "Failed to initialize PS Vita network stack.";
        return false;
    }

    int tmpl = sceHttpCreateTemplate("FNFVita-ModStore/1.0", SCE_HTTP_VERSION_1_1, SCE_TRUE);
    if (tmpl < 0) {
        outError = "HTTP template creation failed.";
        return false;
    }
    sceHttpSetAutoRedirect(tmpl, SCE_TRUE);
    sceHttpsDisableOption(SCE_HTTPS_FLAG_SERVER_VERIFY | SCE_HTTPS_FLAG_KNOWN_CA_CHECK);
    sceHttpsSetSslCallback(tmpl, sslAllowAllCallback, nullptr);

    int conn = sceHttpCreateConnectionWithURL(tmpl, url.c_str(), SCE_TRUE);
    if (conn < 0) {
        sceHttpDeleteTemplate(tmpl);
        outError = "Failed to connect to download host.";
        return false;
    }

    int req = sceHttpCreateRequestWithURL(conn, SCE_HTTP_METHOD_GET, url.c_str(), 0);
    if (req < 0) {
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Failed to create download request.";
        return false;
    }

    if (onProgress) onProgress("DOWNLOADING MOD", "Connecting to GameBanana...", 0.0f);

    if (sceHttpSendRequest(req, nullptr, 0) < 0) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Download failed (check Wi-Fi connection).";
        return false;
    }

    int statusCode = 0;
    sceHttpGetStatusCode(req, &statusCode);
    if (statusCode < 200 || statusCode >= 300) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Download HTTP error: " + std::to_string(statusCode);
        return false;
    }

    unsigned long long contentLen = 0;
    bool hasLen = (sceHttpGetResponseContentLength(req, &contentLen) >= 0 && contentLen > 0);

    FILE* fp = std::fopen(destPath.c_str(), "wb");
    if (!fp) {
        sceHttpDeleteRequest(req);
        sceHttpDeleteConnection(conn);
        sceHttpDeleteTemplate(tmpl);
        outError = "Cannot create temporary file on ux0:.";
        return false;
    }

    std::vector<uint8_t> chunk(32768);
    uint64_t totalRead = 0;
    uint64_t lastUiBytes = 0;

    while (true) {
        int r = sceHttpReadData(req, chunk.data(), static_cast<unsigned int>(chunk.size()));
        if (r < 0) {
            std::fclose(fp);
            sceIoRemove(destPath.c_str());
            sceHttpDeleteRequest(req);
            sceHttpDeleteConnection(conn);
            sceHttpDeleteTemplate(tmpl);
            outError = "Connection lost during download.";
            return false;
        }
        if (r == 0) break;

        if (std::fwrite(chunk.data(), 1, static_cast<size_t>(r), fp) != static_cast<size_t>(r)) {
            std::fclose(fp);
            sceIoRemove(destPath.c_str());
            sceHttpDeleteRequest(req);
            sceHttpDeleteConnection(conn);
            sceHttpDeleteTemplate(tmpl);
            outError = "Write error (not enough space on ux0:?).";
            return false;
        }
        totalRead += static_cast<uint64_t>(r);

        if (onProgress && (totalRead - lastUiBytes >= 65536 || (hasLen && totalRead >= contentLen))) {
            lastUiBytes = totalRead;
            float pct = hasLen ? std::min(1.0f, static_cast<float>(totalRead) / static_cast<float>(contentLen)) : 0.5f;
            std::string msg = hasLen
                ? (formatBytes(totalRead) + " / " + formatBytes(contentLen))
                : ("Downloaded " + formatBytes(totalRead));
            onProgress("DOWNLOADING MOD", msg, pct);
        }
    }

    std::fclose(fp);
    sceHttpDeleteRequest(req);
    sceHttpDeleteConnection(conn);
    sceHttpDeleteTemplate(tmpl);
    return totalRead > 0;
}

bool ModStore::FetchCatalog(std::vector<StoreModEntry>& outEntries,
                            std::string& outError,
                            const ModProgressCallback& onProgress) {
    outEntries.clear();
    std::string body;
    if (!HttpGetToBuffer(GetCatalogUrl(), body, outError, onProgress)) {
        return false;
    }

    json j = json::parse(body, nullptr, false);
    if (j.is_discarded()) {
        outError = "Invalid mods_catalog.json format.";
        return false;
    }

    const json* arr = nullptr;
    if (j.is_array()) {
        arr = &j;
    } else if (j.is_object() && j.contains("mods") && j["mods"].is_array()) {
        arr = &j["mods"];
    }

    if (!arr) {
        outError = "Catalog JSON missing 'mods' array.";
        return false;
    }

    for (const auto& item : *arr) {
        if (!item.is_object()) continue;
        StoreModEntry e;
        e.id            = item.value("id", "");
        e.title         = item.value("title", e.id);
        e.author        = item.value("author", "Unknown");
        e.version       = item.value("version", "1.0");
        e.description   = item.value("description", "");
        e.gamebananaUrl = item.value("gamebanana_url", item.value("page_url", ""));
        e.zipUrl        = item.value("zip_url", "");
        e.folderName    = item.value("folder_name", sanitizeFolderName(e.id.empty() ? e.title : e.id));
        e.sizeMb        = item.value("size_mb", 0.0f);

        // Supporta solo archivi .zip (ignora voci .rar / .7z)
        if (e.zipUrl.empty() || endsWithCI(e.zipUrl, ".rar") || endsWithCI(e.zipUrl, ".7z")) {
            continue;
        }
        outEntries.push_back(e);
    }

    if (outEntries.empty()) {
        outError = "No compatible .zip mods found in catalog.";
        return false;
    }
    return true;
}

bool ModStore::ExtractZipStreaming(const std::string& zipPath,
                                   const std::string& destDir,
                                   std::string& outError,
                                   const ModProgressCallback& onProgress) {
    if (endsWithCI(zipPath, ".rar") || endsWithCI(zipPath, ".7z")) {
        outError = "Unsupported archive format (.rar/.7z). Only .zip is supported.";
        return false;
    }

    FILE* zf = std::fopen(zipPath.c_str(), "rb");
    if (!zf) {
        outError = "Could not open downloaded .zip file.";
        return false;
    }

    std::fseek(zf, 0, SEEK_END);
    long fileSize = std::ftell(zf);
    if (fileSize < 22) {
        std::fclose(zf);
        outError = "Invalid or empty .zip archive.";
        return false;
    }

    // Cerca End of Central Directory (EOCD: 0x06054b50) negli ultimi 65KB
    long searchLen = std::min<long>(fileSize, 65557L);
    std::vector<uint8_t> tail(static_cast<size_t>(searchLen));
    std::fseek(zf, fileSize - searchLen, SEEK_SET);
    std::fread(tail.data(), 1, tail.size(), zf);

    long eocdPos = -1;
    for (long i = searchLen - 22; i >= 0; --i) {
        if (readLE32(tail.data() + i) == 0x06054b50u) {
            eocdPos = i;
            break;
        }
    }
    if (eocdPos < 0) {
        std::fclose(zf);
        outError = "Not a valid .zip archive (EOCD missing).";
        return false;
    }

    uint16_t totalEntries = readLE16(tail.data() + eocdPos + 10);
    uint32_t cdSize       = readLE32(tail.data() + eocdPos + 12);
    uint32_t cdOffset     = readLE32(tail.data() + eocdPos + 16);

    if (cdOffset + cdSize > static_cast<uint32_t>(fileSize)) {
        std::fclose(zf);
        outError = "Corrupted .zip central directory.";
        return false;
    }

    struct ZipEntryInfo {
        std::string name;
        uint16_t method;
        uint32_t compSize;
        uint32_t uncompSize;
        uint32_t localHeaderOffset;
        bool isDir;
    };

    std::vector<uint8_t> cdBuf(cdSize);
    std::fseek(zf, static_cast<long>(cdOffset), SEEK_SET);
    std::fread(cdBuf.data(), 1, cdSize, zf);

    std::vector<ZipEntryInfo> entries;
    entries.reserve(totalEntries);

    size_t off = 0;
    while (off + 46 <= cdBuf.size()) {
        if (readLE32(cdBuf.data() + off) != 0x02014b50u) break;
        uint16_t method    = readLE16(cdBuf.data() + off + 10);
        uint32_t compSz    = readLE32(cdBuf.data() + off + 20);
        uint32_t uncompSz  = readLE32(cdBuf.data() + off + 24);
        uint16_t nameLen   = readLE16(cdBuf.data() + off + 28);
        uint16_t extraLen  = readLE16(cdBuf.data() + off + 30);
        uint16_t commLen   = readLE16(cdBuf.data() + off + 32);
        uint32_t localOff  = readLE32(cdBuf.data() + off + 42);

        if (off + 46 + nameLen > cdBuf.size()) break;
        std::string name(reinterpret_cast<const char*>(cdBuf.data() + off + 46), nameLen);
        std::replace(name.begin(), name.end(), '\\', '/');

        off += 46 + nameLen + extraLen + commLen;

        // Filtra percorsi non sicuri (zip-slip) o metadata macOS
        if (name.empty() || name[0] == '/' || name.find("..") != std::string::npos) continue;
        if (name.rfind("__MACOSX/", 0) == 0) continue;

        ZipEntryInfo zi;
        zi.name = name;
        zi.method = method;
        zi.compSize = compSz;
        zi.uncompSize = uncompSz;
        zi.localHeaderOffset = localOff;
        zi.isDir = (!name.empty() && name.back() == '/');
        entries.push_back(zi);
    }

    // Rileva se tutti i file sono dentro un'unica cartella radice (es. "MyMod/data/...") per evitare doppio annidamento
    std::string commonRoot;
    bool hasCommonRoot = true;
    for (const auto& e : entries) {
        size_t slash = e.name.find('/');
        if (slash == std::string::npos) {
            hasCommonRoot = false;
            break;
        }
        std::string top = e.name.substr(0, slash + 1);
        if (commonRoot.empty()) commonRoot = top;
        else if (commonRoot != top) {
            hasCommonRoot = false;
            break;
        }
    }

    std::string baseOut = destDir;
    if (!baseOut.empty() && baseOut.back() != '/') baseOut += '/';
    mkdirRecursive(baseOut);

    std::vector<uint8_t> inBuf(32768);
    std::vector<uint8_t> outBuf(32768);

    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        std::string relName = (hasCommonRoot && e.name.rfind(commonRoot, 0) == 0)
            ? e.name.substr(commonRoot.size())
            : e.name;
        if (relName.empty()) continue;

        // Ignora eventuali archivi .rar/.7z annidati
        if (endsWithCI(relName, ".rar") || endsWithCI(relName, ".7z")) continue;

        if (onProgress) {
            float pct = entries.empty() ? 1.0f : static_cast<float>(i + 1) / static_cast<float>(entries.size());
            onProgress("EXTRACTING MOD",
                       "[" + std::to_string(i + 1) + "/" + std::to_string(entries.size()) + "] " + relName,
                       pct);
        }

        std::string fullOut = baseOut + relName;
        if (e.isDir) {
            mkdirRecursive(fullOut);
            continue;
        }

        size_t lastSlash = fullOut.find_last_of('/');
        if (lastSlash != std::string::npos) {
            mkdirRecursive(fullOut.substr(0, lastSlash));
        }

        // Legge Local File Header (30 byte)
        uint8_t lfh[30];
        std::fseek(zf, static_cast<long>(e.localHeaderOffset), SEEK_SET);
        if (std::fread(lfh, 1, 30, zf) != 30 || readLE32(lfh) != 0x04034b50u) {
            std::fclose(zf);
            outError = "Corrupted local header in .zip.";
            return false;
        }
        uint16_t lfNameLen  = readLE16(lfh + 26);
        uint16_t lfExtraLen = readLE16(lfh + 28);
        std::fseek(zf, static_cast<long>(e.localHeaderOffset + 30 + lfNameLen + lfExtraLen), SEEK_SET);

        FILE* outFp = std::fopen(fullOut.c_str(), "wb");
        if (!outFp) {
            std::fclose(zf);
            outError = "Failed to write extracted file: " + relName;
            return false;
        }

        if (e.method == 0) {
            // STORE (non compresso)
            uint32_t rem = e.compSize;
            while (rem > 0) {
                size_t toRead = std::min<size_t>(rem, inBuf.size());
                size_t got = std::fread(inBuf.data(), 1, toRead, zf);
                if (got == 0) break;
                std::fwrite(inBuf.data(), 1, got, outFp);
                rem -= static_cast<uint32_t>(got);
            }
        } else if (e.method == 8) {
            // DEFLATE streaming con zlib
            z_stream zs{};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                std::fclose(outFp);
                std::fclose(zf);
                outError = "zlib inflateInit2 failed.";
                return false;
            }
            uint32_t rem = e.compSize;
            int zret = Z_OK;
            while (rem > 0 && zret != Z_STREAM_END) {
                size_t toRead = std::min<size_t>(rem, inBuf.size());
                size_t got = std::fread(inBuf.data(), 1, toRead, zf);
                if (got == 0) break;
                rem -= static_cast<uint32_t>(got);

                zs.next_in  = inBuf.data();
                zs.avail_in = static_cast<uInt>(got);
                do {
                    zs.next_out  = outBuf.data();
                    zs.avail_out = static_cast<uInt>(outBuf.size());
                    zret = inflate(&zs, Z_NO_FLUSH);
                    if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
                        inflateEnd(&zs);
                        std::fclose(outFp);
                        std::fclose(zf);
                        outError = "Decompression error on " + relName;
                        return false;
                    }
                    size_t have = outBuf.size() - zs.avail_out;
                    if (have > 0) std::fwrite(outBuf.data(), 1, have, outFp);
                } while (zs.avail_out == 0);
            }
            inflateEnd(&zs);
        } else {
            std::fclose(outFp);
            std::fclose(zf);
            outError = "Unsupported zip compression method (" + std::to_string(e.method) + ").";
            return false;
        }

        std::fclose(outFp);
    }

    std::fclose(zf);
    return true;
}

bool ModStore::DownloadAndInstallMod(const StoreModEntry& entry,
                                     std::string& outError,
                                     const ModProgressCallback& onProgress) {
    if (endsWithCI(entry.zipUrl, ".rar") || endsWithCI(entry.zipUrl, ".7z")) {
        outError = "Only .zip archives are supported (.rar/.7z ignored).";
        return false;
    }

    sceIoMkdir(ModManager::BASE_DIR, 0777);
    sceIoMkdir(ModManager::MODS_DIR, 0777);
    sceIoRemove(TEMP_ZIP_PATH);

    // 1. Download streaming su ux0:data/FNFVita/temp_mod.zip
    if (!HttpDownloadToFile(entry.zipUrl, TEMP_ZIP_PATH, outError, onProgress)) {
        sceIoRemove(TEMP_ZIP_PATH);
        return false;
    }

    // 2. Estrazione streaming in ux0:data/FNFVita/mods/<FolderName>/
    std::string folder = sanitizeFolderName(entry.folderName.empty() ? entry.title : entry.folderName);
    std::string destDir = std::string(ModManager::MODS_DIR) + folder;

    bool extracted = ExtractZipStreaming(TEMP_ZIP_PATH, destDir, outError, onProgress);
    // Elimina sempre il file temporaneo subito dopo l'estrazione
    sceIoRemove(TEMP_ZIP_PATH);
    if (!extracted) return false;

    // Se la mod non include _polymod_meta.json, crealo dai metadati del catalogo (inclusa attribuzione autore)
    std::string metaPath = destDir + "/_polymod_meta.json";
    if (!ModManager::FileExists(metaPath)) {
        json meta;
        meta["title"] = entry.title;
        meta["author"] = entry.author;
        meta["description"] = entry.description;
        meta["mod_version"] = entry.version;
        if (!entry.gamebananaUrl.empty()) meta["source"] = entry.gamebananaUrl;
        std::ofstream mf(metaPath);
        if (mf.is_open()) mf << meta.dump(2);
    }

    // 3. Ottimizzazione automatica PNG (>2048px) + Sparrow XML con barra di progresso
    ModOptimizer::OptimizeModFolder(destDir, onProgress, true);
    return true;
}
