#include "ModOptimizer.hpp"
#include "ModManager.hpp"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <png.h>
#include <tinyxml2.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
    std::string toLowerCopy(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    bool endsWithCI(const std::string& s, const std::string& suffix) {
        if (s.size() < suffix.size()) return false;
        return toLowerCopy(s.substr(s.size() - suffix.size())) == toLowerCopy(suffix);
    }

    std::string fileNameOnly(const std::string& path) {
        size_t pos = path.find_last_of('/');
        return (pos == std::string::npos) ? path : path.substr(pos + 1);
    }

    void collectPngFilesRecursive(const std::string& dirPath, std::vector<std::string>& outPngs) {
        SceUID dfd = sceIoDopen(dirPath.c_str());
        if (dfd < 0) return;

        SceIoDirent ent;
        while (true) {
            std::memset(&ent, 0, sizeof(ent));
            if (sceIoDread(dfd, &ent) <= 0) break;

            std::string name = ent.d_name;
            if (name == "." || name == ".." || name.empty()) continue;

            std::string full = dirPath;
            if (!full.empty() && full.back() != '/') full += '/';
            full += name;

            if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
                collectPngFilesRecursive(full, outPngs);
            } else {
                // Ignora archivi .rar/.7z e file sorgente/non-PNG (.astc, .pdn, .psd)
                if (endsWithCI(name, ".rar") || endsWithCI(name, ".7z") ||
                    endsWithCI(name, ".astc") || endsWithCI(name, ".pdn") || endsWithCI(name, ".psd")) continue;
                if (endsWithCI(name, ".png")) {
                    outPngs.push_back(full);
                }
            }
        }
        sceIoDclose(dfd);
    }

    bool updateMatchingSparrowXml(const std::string& pngPath, int div) {
        if (div <= 1 || pngPath.size() <= 4) return false;
        std::string base = pngPath.substr(0, pngPath.size() - 4);
        std::string xmlPath = base + ".xml";
        if (!ModManager::FileExists(xmlPath)) {
            xmlPath = base + ".XML";
            if (!ModManager::FileExists(xmlPath)) return false;
        }

        tinyxml2::XMLDocument doc;
        if (doc.LoadFile(xmlPath.c_str()) != tinyxml2::XML_SUCCESS) return false;

        tinyxml2::XMLElement* root = doc.FirstChildElement("TextureAtlas");
        if (!root) return false;

        // Salva il fattore di scala cumulativo cosi' SparrowAtlas disegna alla dimensione originale 1:1
        float prevScale = root->FloatAttribute("vitaScale", 1.0f);
        if (prevScale <= 0.0f) prevScale = 1.0f;
        root->SetAttribute("vitaScale", prevScale * static_cast<float>(div));

        const double inv = 1.0 / static_cast<double>(div);
        auto scaleAttr = [&](tinyxml2::XMLElement* el, const char* attr, bool clampPositive) {
            if (!el->Attribute(attr)) return;
            int v = el->IntAttribute(attr, 0);
            int nv = static_cast<int>(std::lround(static_cast<double>(v) * inv));
            if (clampPositive && v > 0 && nv < 1) nv = 1;
            el->SetAttribute(attr, nv);
        };

        for (tinyxml2::XMLElement* st = root->FirstChildElement("SubTexture");
             st != nullptr;
             st = st->NextSiblingElement("SubTexture")) {
            scaleAttr(st, "x", false);
            scaleAttr(st, "y", false);
            scaleAttr(st, "width", true);
            scaleAttr(st, "height", true);
            scaleAttr(st, "frameX", false);
            scaleAttr(st, "frameY", false);
            scaleAttr(st, "frameWidth", true);
            scaleAttr(st, "frameHeight", true);
        }

        return doc.SaveFile(xmlPath.c_str()) == tinyxml2::XML_SUCCESS;
    }

    // Ritorna: 0 = nessuna modifica necessaria, 1 = ridimensionato con successo, -1 = errore
    int downscalePngIfNeeded(const std::string& pngPath, int maxDim, int& outDiv) {
        outDiv = 1;

        FILE* fp = std::fopen(pngPath.c_str(), "rb");
        if (!fp) return -1;

        unsigned char sig[8];
        if (std::fread(sig, 1, 8, fp) != 8 || png_sig_cmp(sig, 0, 8) != 0) {
            std::fclose(fp);
            return 0;
        }

        png_structp pngPtr = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (!pngPtr) { std::fclose(fp); return -1; }

        png_infop infoPtr = png_create_info_struct(pngPtr);
        if (!infoPtr) {
            png_destroy_read_struct(&pngPtr, nullptr, nullptr);
            std::fclose(fp);
            return -1;
        }

        if (setjmp(png_jmpbuf(pngPtr))) {
            png_destroy_read_struct(&pngPtr, &infoPtr, nullptr);
            std::fclose(fp);
            return -1;
        }

        png_init_io(pngPtr, fp);
        png_set_sig_bytes(pngPtr, 8);
        png_read_info(pngPtr, infoPtr);

        png_uint_32 srcW = png_get_image_width(pngPtr, infoPtr);
        png_uint_32 srcH = png_get_image_height(pngPtr, infoPtr);
        int bitDepth     = png_get_bit_depth(pngPtr, infoPtr);
        int colorType    = png_get_color_type(pngPtr, infoPtr);
        int interlace    = png_get_interlace_type(pngPtr, infoPtr);

        if (static_cast<int>(srcW) <= maxDim && static_cast<int>(srcH) <= maxDim) {
            png_destroy_read_struct(&pngPtr, &infoPtr, nullptr);
            std::fclose(fp);
            return 0;
        }

        int div = 1;
        while (static_cast<int>(srcW / div) > maxDim || static_cast<int>(srcH / div) > maxDim) {
            div *= 2;
        }
        outDiv = div;

        png_uint_32 dstW = std::max<png_uint_32>(1, srcW / div);
        png_uint_32 dstH = std::max<png_uint_32>(1, srcH / div);

        if (bitDepth == 16) png_set_strip_16(pngPtr);
        if (colorType == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(pngPtr);
        if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8) png_set_expand_gray_1_2_4_to_8(pngPtr);
        if (png_get_valid(pngPtr, infoPtr, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(pngPtr);
        if (colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(pngPtr);
        if (colorType == PNG_COLOR_TYPE_RGB || colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_PALETTE) {
            png_set_filler(pngPtr, 0xFF, PNG_FILLER_AFTER);
        }
        png_read_update_info(pngPtr, infoPtr);

        std::vector<unsigned char> dstBuf(static_cast<size_t>(dstW) * dstH * 4, 0);

        if (interlace == PNG_INTERLACE_NONE) {
            // Decodifica streaming: tiene in RAM solo `div` righe sorgenti alla volta
            std::vector<unsigned char> rowBand(static_cast<size_t>(div) * srcW * 4, 0);
            png_uint_32 rowsRead = 0;

            for (png_uint_32 dy = 0; dy < dstH; ++dy) {
                png_uint_32 bandRows = std::min<png_uint_32>(div, srcH - rowsRead);
                for (png_uint_32 r = 0; r < bandRows; ++r) {
                    png_read_row(pngPtr, rowBand.data() + static_cast<size_t>(r) * srcW * 4, nullptr);
                }
                rowsRead += bandRows;

                unsigned char* dstRow = dstBuf.data() + static_cast<size_t>(dy) * dstW * 4;
                for (png_uint_32 dx = 0; dx < dstW; ++dx) {
                    unsigned int sumR = 0, sumG = 0, sumB = 0, sumA = 0, count = 0;
                    png_uint_32 sx0 = dx * div;
                    png_uint_32 sx1 = std::min<png_uint_32>(sx0 + div, srcW);
                    for (png_uint_32 r = 0; r < bandRows; ++r) {
                        const unsigned char* sRow = rowBand.data() + static_cast<size_t>(r) * srcW * 4;
                        for (png_uint_32 sx = sx0; sx < sx1; ++sx) {
                            const unsigned char* px = sRow + static_cast<size_t>(sx) * 4;
                            sumR += px[0];
                            sumG += px[1];
                            sumB += px[2];
                            sumA += px[3];
                            ++count;
                        }
                    }
                    if (count > 0) {
                        dstRow[dx * 4 + 0] = static_cast<unsigned char>(sumR / count);
                        dstRow[dx * 4 + 1] = static_cast<unsigned char>(sumG / count);
                        dstRow[dx * 4 + 2] = static_cast<unsigned char>(sumB / count);
                        dstRow[dx * 4 + 3] = static_cast<unsigned char>(sumA / count);
                    }
                }
            }
            // Consuma eventuali righe residue se srcH non e' multiplo di div
            while (rowsRead < srcH) {
                png_read_row(pngPtr, rowBand.data(), nullptr);
                ++rowsRead;
            }
        } else {
            // Fallback per PNG interlacciati (Adam7)
            std::vector<unsigned char> fullSrc(static_cast<size_t>(srcW) * srcH * 4);
            std::vector<png_bytep> rowPtrs(srcH);
            for (png_uint_32 y = 0; y < srcH; ++y) {
                rowPtrs[y] = fullSrc.data() + static_cast<size_t>(y) * srcW * 4;
            }
            png_read_image(pngPtr, rowPtrs.data());

            for (png_uint_32 dy = 0; dy < dstH; ++dy) {
                unsigned char* dstRow = dstBuf.data() + static_cast<size_t>(dy) * dstW * 4;
                png_uint_32 sy0 = dy * div;
                png_uint_32 sy1 = std::min<png_uint_32>(sy0 + div, srcH);
                for (png_uint_32 dx = 0; dx < dstW; ++dx) {
                    unsigned int sumR = 0, sumG = 0, sumB = 0, sumA = 0, count = 0;
                    png_uint_32 sx0 = dx * div;
                    png_uint_32 sx1 = std::min<png_uint_32>(sx0 + div, srcW);
                    for (png_uint_32 sy = sy0; sy < sy1; ++sy) {
                        const unsigned char* sRow = fullSrc.data() + static_cast<size_t>(sy) * srcW * 4;
                        for (png_uint_32 sx = sx0; sx < sx1; ++sx) {
                            const unsigned char* px = sRow + static_cast<size_t>(sx) * 4;
                            sumR += px[0];
                            sumG += px[1];
                            sumB += px[2];
                            sumA += px[3];
                            ++count;
                        }
                    }
                    if (count > 0) {
                        dstRow[dx * 4 + 0] = static_cast<unsigned char>(sumR / count);
                        dstRow[dx * 4 + 1] = static_cast<unsigned char>(sumG / count);
                        dstRow[dx * 4 + 2] = static_cast<unsigned char>(sumB / count);
                        dstRow[dx * 4 + 3] = static_cast<unsigned char>(sumA / count);
                    }
                }
            }
        }

        png_read_end(pngPtr, nullptr);
        png_destroy_read_struct(&pngPtr, &infoPtr, nullptr);
        std::fclose(fp);

        // Salva il PNG ridimensionato in un file temporaneo e sostituisce l'originale
        std::string tmpPath = pngPath + ".opt.tmp";
        FILE* outFp = std::fopen(tmpPath.c_str(), "wb");
        if (!outFp) return -1;

        png_structp wPng = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (!wPng) { std::fclose(outFp); return -1; }
        png_infop wInfo = png_create_info_struct(wPng);
        if (!wInfo) {
            png_destroy_write_struct(&wPng, nullptr);
            std::fclose(outFp);
            return -1;
        }
        if (setjmp(png_jmpbuf(wPng))) {
            png_destroy_write_struct(&wPng, &wInfo);
            std::fclose(outFp);
            sceIoRemove(tmpPath.c_str());
            return -1;
        }

        png_init_io(wPng, outFp);
        png_set_compression_level(wPng, 3);
        png_set_IHDR(wPng, wInfo, dstW, dstH, 8, PNG_COLOR_TYPE_RGBA,
                     PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
        png_write_info(wPng, wInfo);

        for (png_uint_32 y = 0; y < dstH; ++y) {
            png_write_row(wPng, dstBuf.data() + static_cast<size_t>(y) * dstW * 4);
        }
        png_write_end(wPng, nullptr);
        png_destroy_write_struct(&wPng, &wInfo);
        std::fclose(outFp);

        sceIoRemove(pngPath.c_str());
        if (sceIoRename(tmpPath.c_str(), pngPath.c_str()) < 0) {
            sceIoRemove(tmpPath.c_str());
            return -1;
        }
        return 1;
    }
}

bool ModOptimizer::IsModOptimized(const std::string& modFolderPath) {
    std::string marker = modFolderPath;
    if (!marker.empty() && marker.back() != '/') marker += '/';
    marker += MARKER_FILE;
    FILE* f = std::fopen(marker.c_str(), "rb");
    if (!f) return false;
    char buf[256] = {};
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    std::string content(buf);
    return content.find("version=2") != std::string::npos &&
           content.find("max_dim=1024") != std::string::npos;
}

ModOptimizeStats ModOptimizer::OptimizeModFolder(const std::string& modFolderPath,
                                                 const ModProgressCallback& onProgress,
                                                 bool force) {
    ModOptimizeStats stats;
    if (!force && IsModOptimized(modFolderPath)) return stats;

    if (onProgress) onProgress("OPTIMIZING TEXTURES", "Scanning mod PNG files...", 0.0f);

    std::vector<std::string> pngFiles;
    collectPngFilesRecursive(modFolderPath, pngFiles);
    stats.scannedPngs = static_cast<int>(pngFiles.size());

    for (size_t i = 0; i < pngFiles.size(); ++i) {
        const std::string& path = pngFiles[i];
        float pct = pngFiles.empty() ? 1.0f : static_cast<float>(i) / static_cast<float>(pngFiles.size());
        if (onProgress) {
            onProgress("OPTIMIZING TEXTURES",
                       "[" + std::to_string(i + 1) + "/" + std::to_string(pngFiles.size()) + "] " + fileNameOnly(path),
                       pct);
        }

        int div = 1;
        int res = downscalePngIfNeeded(path, MAX_TEX_DIM, div);
        if (res == 1) {
            stats.resizedPngs++;
            if (updateMatchingSparrowXml(path, div)) {
                stats.updatedXmls++;
            }
        } else if (res < 0) {
            stats.failedFiles++;
        }
    }

    if (onProgress) {
        onProgress("OPTIMIZING TEXTURES",
                   "Done! Resized " + std::to_string(stats.resizedPngs) + " PNG(s), updated " + std::to_string(stats.updatedXmls) + " XML(s).",
                   1.0f);
    }

    std::string marker = modFolderPath;
    if (!marker.empty() && marker.back() != '/') marker += '/';
    marker += MARKER_FILE;
    FILE* mf = std::fopen(marker.c_str(), "wb");
    if (mf) {
        std::fprintf(mf, "version=%d\nmax_dim=%d\noptimized=1\nscanned=%d\nresized=%d\nxml_updated=%d\n",
                     MARKER_VERSION, MAX_TEX_DIM, stats.scannedPngs, stats.resizedPngs, stats.updatedXmls);
        std::fclose(mf);
    }
    return stats;
}

void ModOptimizer::OptimizeEnabledMods(const ModManager& mgr, const ModProgressCallback& onProgress) {
    for (const auto& m : mgr.GetMods()) {
        if (!m.enabled) continue;
        std::string modPath = std::string(ModManager::MODS_DIR) + m.folderName;
        if (!IsModOptimized(modPath)) {
            OptimizeModFolder(modPath, onProgress, false);
        }
    }
}
