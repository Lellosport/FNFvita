#pragma once
#include <vita2d.h>
#include <tinyxml2.h>
#include <string>
#include <vector>
#include <map>
#include <cmath>
#include <algorithm>
#include <sstream>
#include <fstream>
#include "ModManager.hpp"

struct SubTexture {
    int x, y, w, h;
    int frameX, frameY, frameW, frameH;
    bool rotated;
    int frameIdx = 0;
};

struct SparrowAtlas {
    vita2d_texture *tex = nullptr;
    float atlasScale = 1.0f;
    std::map<std::string, std::vector<SubTexture>> anims;

    bool load(const char *png_path, const char *meta_path) {
        free();
        std::string rPng  = g_modManager.ResolveAssetPath(png_path ? png_path : "");
        std::string rMeta = g_modManager.ResolveAssetPath(meta_path ? meta_path : "");
        tex = vita2d_load_PNG_file(rPng.c_str());
        if (!tex) return false;

        if (rMeta.rfind(".txt") != std::string::npos || rMeta.rfind(".TXT") != std::string::npos) {
            return loadPacker(rMeta.c_str());
        } else {
            return loadSparrow(rMeta.c_str());
        }
    }

    bool loadSparrow(const char *xml_path) {
        tinyxml2::XMLDocument doc;
        if (doc.LoadFile(xml_path) != tinyxml2::XML_SUCCESS) return false;

        tinyxml2::XMLElement *root = doc.FirstChildElement("TextureAtlas");
        if (!root) return false;
        atlasScale = root->FloatAttribute("vitaScale", 1.0f);
        if (atlasScale <= 0.0f) atlasScale = 1.0f;

        for (tinyxml2::XMLElement *el = root->FirstChildElement("SubTexture"); el; el = el->NextSiblingElement("SubTexture")) {
            const char *nameAttr = el->Attribute("name");
            if (!nameAttr) continue;
            std::string fullName(nameAttr);

            std::string prefix = fullName;
            if (prefix.length() > 4) {
                bool last4digits = true;
                for (size_t i = prefix.length() - 4; i < prefix.length(); i++) {
                    if (prefix[i] < '0' || prefix[i] > '9') last4digits = false;
                }
                if (last4digits) prefix = prefix.substr(0, prefix.length() - 4);
            }

            SubTexture st;
            st.x = el->IntAttribute("x", 0);
            st.y = el->IntAttribute("y", 0);
            st.w = el->IntAttribute("width", 0);
            st.h = el->IntAttribute("height", 0);
            st.frameX = el->IntAttribute("frameX", 0);
            st.frameY = el->IntAttribute("frameY", 0);
            st.frameW = el->IntAttribute("frameWidth", st.w);
            st.frameH = el->IntAttribute("frameHeight", st.h);
            st.rotated = el->BoolAttribute("rotated", false);
            st.frameIdx = 0;
            if (fullName.length() > prefix.length()) {
                try { st.frameIdx = std::stoi(fullName.substr(prefix.length())); } catch (...) {}
            }

            anims[prefix].push_back(st);
        }
        for (auto &kv : anims) {
            std::stable_sort(kv.second.begin(), kv.second.end(),
                [](const SubTexture &a, const SubTexture &b) { return a.frameIdx < b.frameIdx; });
        }
        return !anims.empty();
    }

    bool loadPacker(const char *txt_path) {
        std::ifstream file(txt_path);
        if (!file.is_open()) return false;

        std::string line;
        while (std::getline(file, line)) {
            if (line.empty() || line[0] == '#') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;

            std::string name = line.substr(0, eq);
            // Rimuovi spazi bianchi finali dal nome
            while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '\r')) name.pop_back();

            std::string vals = line.substr(eq + 1);
            std::stringstream ss(vals);
            int x, y, w, h;
            if (!(ss >> x >> y >> w >> h)) continue;

            std::string prefix = name;
            // Rimuovi eventuali numeri finali (es. trees_0 -> trees)
            while (!prefix.empty() && prefix.back() >= '0' && prefix.back() <= '9') prefix.pop_back();
            if (!prefix.empty() && prefix.back() == '_') prefix.pop_back();
            if (prefix.empty()) prefix = name;

            SubTexture st;
            st.x = x; st.y = y; st.w = w; st.h = h;
            st.frameX = 0; st.frameY = 0; st.frameW = w; st.frameH = h;
            st.rotated = false;
            st.frameIdx = 0;
            size_t numStart = name.size();
            while (numStart > 0 && name[numStart - 1] >= '0' && name[numStart - 1] <= '9') numStart--;
            if (numStart < name.size()) {
                try { st.frameIdx = std::stoi(name.substr(numStart)); } catch (...) {}
            }

            anims[prefix].push_back(st);
            if (name.size() > 4) {
                bool last4Digits = true;
                for (size_t k = name.size() - 4; k < name.size(); k++) {
                    if (name[k] < '0' || name[k] > '9') { last4Digits = false; break; }
                }
                if (last4Digits) {
                    std::string prefix4 = name.substr(0, name.size() - 4);
                    if (prefix4 != prefix) {
                        SubTexture st4 = st;
                        try { st4.frameIdx = std::stoi(name.substr(name.size() - 4)); } catch (...) {}
                        anims[prefix4].push_back(st4);
                    }
                }
            }
            anims[name].push_back(st);
        }
        for (auto &kv : anims) {
            std::stable_sort(kv.second.begin(), kv.second.end(),
                [](const SubTexture &a, const SubTexture &b) { return a.frameIdx < b.frameIdx; });
        }
        return !anims.empty();
    }

    std::string findBestPrefix(const std::string &requested) const {
        if (requested.empty() || anims.empty()) return "";
        if (anims.count(requested)) return requested;

        std::string trimmed = requested;
        while (!trimmed.empty() && trimmed.back() == '0') {
            trimmed.pop_back();
            if (anims.count(trimmed)) return trimmed;
        }

        auto toLow = [](std::string s) {
            for (char &c : s) if (c >= 'A' && c <= 'Z') c += 32;
            return s;
        };
        std::string reqLow = toLow(trimmed.empty() ? requested : trimmed);
        for (const auto &kv : anims) {
            std::string kLow = toLow(kv.first);
            if (kLow.find(reqLow) == 0 || reqLow.find(kLow) == 0) return kv.first;
        }
        return "";
    }

    const SubTexture* getFrame(const std::string &prefix, int frameIdx, bool loop = true) const {
        auto it = anims.find(prefix);
        if (it == anims.end() || it->second.empty()) {
            std::string alt = findBestPrefix(prefix);
            if (!alt.empty()) it = anims.find(alt);
            if (it == anims.end() || it->second.empty()) return nullptr;
        }
        const auto &frames = it->second;
        int total = (int)frames.size();
        int idx = loop ? (frameIdx % total) : std::min(frameIdx, total - 1);
        if (idx < 0) idx = 0;
        return &frames[idx];
    }

    void drawFrame(const std::string &prefix, int frameIdx, float x, float y, float scaleX, float scaleY, bool flipX = false, bool loop = true, unsigned int tint = 0xFFFFFFFF) {
        if (!tex) return;
        std::string actual = anims.count(prefix) ? prefix : findBestPrefix(prefix);
        const SubTexture *pst = getFrame(actual, frameIdx, loop);
        if (!pst || pst->w <= 0 || pst->h <= 0) return;
        const SubTexture &st = *pst;

        float sx = std::fabs(scaleX) * atlasScale;
        float sy = std::fabs(scaleY) * atlasScale;

        float fw = (float)(st.frameW > 0 ? st.frameW : st.w);
        float drawX = flipX ? (x + (fw + st.frameX - st.w) * sx) : (x - (st.frameX * sx));
        float drawY = y - (st.frameY * sy);

        if (st.rotated) {
            float centerX = drawX + (st.h * sx) * 0.5f;
            float centerY = drawY + (st.w * sy) * 0.5f;
            vita2d_draw_texture_part_scale_rotate(
                tex, centerX, centerY, st.x, st.y, st.w, st.h,
                sx, flipX ? -sy : sy, -1.57079632679f
            );
        } else {
            if (tint == 0xFFFFFFFF) {
                if (flipX) {
                    vita2d_draw_texture_part_scale(tex, drawX + (st.w * sx), drawY, st.x, st.y, st.w, st.h, -sx, sy);
                } else {
                    vita2d_draw_texture_part_scale(tex, drawX, drawY, st.x, st.y, st.w, st.h, sx, sy);
                }
            } else {
                if (flipX) {
                    vita2d_draw_texture_tint_part_scale(tex, drawX + (st.w * sx), drawY, st.x, st.y, st.w, st.h, -sx, sy, tint);
                } else {
                    vita2d_draw_texture_tint_part_scale(tex, drawX, drawY, st.x, st.y, st.w, st.h, sx, sy, tint);
                }
            }
        }
    }

    void free() {
        if (tex) {
            vita2d_free_texture(tex);
            tex = nullptr;
        }
        anims.clear();
        atlasScale = 1.0f;
    }
};
