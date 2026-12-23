#pragma once
#include "atlas.hpp"
#include <string>
#include <cctype>

struct AlphabetRenderer {
    SparrowAtlas atlas;

    bool load(const char *png_path, const char *xml_path) {
        return atlas.load(png_path, xml_path);
    }

    std::string charToPrefix(char c) const {
        if (c >= 'a' && c <= 'z') c = (char)std::toupper((unsigned char)c);
        if (c >= 'A' && c <= 'Z') {
            std::string s(1, c);
            return s + " bold";
        }
        if (c >= '0' && c <= '9') return std::string(1, c);
        if (c == '!') return "exclamation point";
        if (c == '?') return "question mark";
        if (c == '.') return "period";
        if (c == ',') return "comma";
        if (c == '\'') return "apostrophe";
        if (c == '-') return "-";
        if (c == ':') return ":";
        if (c == '<') return "<";
        if (c == '>') return ">";
        if (c == '+') return "+";
        if (c == '%') return "%";
        return "";
    }

    float getWidth(const std::string &text, float scale = 0.75f) const {
        float w = 0.0f;
        for (char c : text) {
            if (c == ' ') {
                w += 34.0f * scale;
                continue;
            }
            std::string p = charToPrefix(c);
            auto it = atlas.anims.find(p);
            if (it != atlas.anims.end() && !it->second.empty()) {
                const SubTexture &st = it->second[0];
                float charW = st.rotated ? (float)st.h : (float)st.w;
                w += (charW + 4.0f) * scale;
            } else {
                w += 28.0f * scale;
            }
        }
        return w;
    }

    void drawText(const std::string &text, float x, float y, float scale = 0.75f, float animTimerMs = 0.0f) {
        float curX = x;
        int frame = (int)((animTimerMs / 1000.0f) * 12.0f);
        for (size_t i = 0; i < text.size(); i++) {
            char c = text[i];
            if (c == ' ') {
                curX += 34.0f * scale;
                continue;
            }
            std::string p = charToPrefix(c);
            auto it = atlas.anims.find(p);
            if (it != atlas.anims.end() && !it->second.empty()) {
                const SubTexture &st = it->second[0];
                float charW = st.rotated ? (float)st.h : (float)st.w;
                float charH = st.rotated ? (float)st.w : (float)st.h;
                // Allinea la linea di base dei caratteri (utile per punti/trattini)
                float baseOffsetY = (68.0f - charH) * scale;
                atlas.drawFrame(p, frame + (int)i, curX, y + baseOffsetY, scale, scale, false, true);
                curX += (charW + 4.0f) * scale;
            } else {
                curX += 28.0f * scale;
            }
        }
    }

    void drawCentered(const std::string &text, float centerX, float y, float scale = 0.75f, float animTimerMs = 0.0f) {
        float w = getWidth(text, scale);
        drawText(text, centerX - w * 0.5f, y, scale, animTimerMs);
    }

    void free() {
        atlas.free();
    }
};
