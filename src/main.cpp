#include <psp2/kernel/processmgr.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/power.h>
#include <psp2/display.h>
#include <psp2/io/stat.h>
#include <vita2d.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include <string>
#include <map>

#include "atlas.hpp"
#include "alphabet.hpp"
#include "audio.hpp"
#include "song.hpp"
#include "sserafim_lipsync_data.hpp"
#include "ModManager.hpp"
#include "PreBootLauncher.hpp"

ModManager g_modManager;

static inline vita2d_texture* loadPngVfs(const std::string &path) {
    std::string resolved = g_modManager.ResolveAssetPath(path);
    return vita2d_load_PNG_file(resolved.c_str());
}

int _newlib_heap_size_user = 192 * 1024 * 1024;

// Fattore di proiezione esatto tra finestra V-Slice (1280x720) e schermo PS Vita (960x544)
static constexpr float VITA_VIEW_SCALE = 960.0f / 1280.0f; // 0.75f

enum class GameState {
    TITLE_SCREEN,
    MAIN_MENU,
    OPTIONS_MENU,
    CREDITS_MENU,
    STORY_MENU,
    FREEPLAY_MENU,
    DIALOGUE,
    GAMEPLAY,
    GAME_OVER,
    VIDEO_CUTSCENE,
    RESULTS
};

static std::string resolveImageBase(const std::string &rawPath, const std::string &stageDir = "shared") {
    std::string lib = stageDir;
    std::string sub = rawPath;
    size_t colon = rawPath.find(':');
    if (colon != std::string::npos) {
        lib = rawPath.substr(0, colon);
        sub = rawPath.substr(colon + 1);
    }

    std::string root = getAssetRoot();
    std::vector<std::string> candidates;
    if (!lib.empty() && lib != "default") {
        candidates.push_back(root + "/" + lib + "/images/" + sub);
    }
    candidates.push_back(root + "/shared/images/" + sub);
    candidates.push_back(root + "/images/" + sub);
    candidates.push_back("app0:/assets/images/" + sub);

    for (const auto &c : candidates) {
        if (fileExists(c + ".png")) return c;
    }
    return "";
}

// Trasforma un punto mondo V-Slice (wx, wy) in coordinate schermo PS Vita (960x544)
inline void worldToVitaScreen(float wx, float wy, float camFocusX, float camFocusY, float scrollX, float scrollY, float camZoom, float &outX, float &outY) {
    float camScrollX = camFocusX - 640.0f;
    float camScrollY = camFocusY - 360.0f;
    float relX = (wx - camScrollX * scrollX) - 640.0f;
    float relY = (wy - camScrollY * scrollY) - 360.0f;
    outX = 480.0f + (relX * camZoom) * VITA_VIEW_SCALE;
    outY = 272.0f + (relY * camZoom) * VITA_VIEW_SCALE;
}

struct DynamicCharacter {
    CharacterDef def;
    SparrowAtlas atlas;
    std::string loadedStageDir;
    std::map<std::string, SparrowAtlas> extraAtlases; // Per personaggi renderType="multisparrow"
    bool loaded = false;

    std::string currentState = "idle";
    float animTimer = 0.0f;
    float holdTimer = 0.0f;
    bool loopCurrent = true;
    int gfDanceDir = 0;
    float baseFrameW = 300.0f;
    float baseFrameH = 400.0f;

    void unload() {
        for (auto &kv : extraAtlases) {
            kv.second.free();
        }
        extraAtlases.clear();
        if (loaded) {
            atlas.free();
            loaded = false;
        }
    }

    bool load(const std::string &charId, const std::string &stageDir, const std::string &fallbackBase) {
        unload();
        loadedStageDir = stageDir;
        loadCharacterDef(charId, def);
        std::string base = resolveImageBase(def.assetPath, stageDir);
        if (base.empty()) base = fallbackBase;

        if (!base.empty() && fileExists(base + ".png")) {
            if (fileExists(base + ".xml"))
                loaded = atlas.load((base + ".png").c_str(), (base + ".xml").c_str());
            else if (fileExists(base + ".txt"))
                loaded = atlas.load((base + ".png").c_str(), (base + ".txt").c_str());
        }
        currentState = "idle";
        animTimer = 0.0f;
        holdTimer = 0.0f;

        // Misura il frameWidth/frameHeight di riferimento dell'idle (come in BaseCharacter.hx di V-Slice)
        std::string idleP = resolveAnimPrefix("idle");
        if (charId == "spirit" && def.scale > 5.0f) { def.scale = 10.5f; def.offsetX += 95.0f; def.offsetY += 195.0f; }
        const SubTexture *st = atlas.getFrame(idleP, 0, true);
        if (st) {
            baseFrameW = (float)(st->frameW > 0 ? st->frameW : st->w) * atlas.atlasScale * def.scale;
            baseFrameH = (float)(st->frameH > 0 ? st->frameH : st->h) * atlas.atlasScale * def.scale;
        }
        return loaded;
    }

    SparrowAtlas* getAtlasForState(const std::string &stateName) {
        auto it = def.anims.find(stateName);
        if (it != def.anims.end() && !it->second.assetPath.empty() && it->second.assetPath != def.assetPath) {
            const std::string &ap = it->second.assetPath;
            auto ait = extraAtlases.find(ap);
            if (ait == extraAtlases.end()) {
                SparrowAtlas extra;
                std::string base = resolveImageBase(ap, loadedStageDir);
                if (!base.empty() && fileExists(base + ".png")) {
                    if (fileExists(base + ".xml")) extra.load((base + ".png").c_str(), (base + ".xml").c_str());
                    else if (fileExists(base + ".txt")) extra.load((base + ".png").c_str(), (base + ".txt").c_str());
                }
                if (extra.tex && !def.isPixel) {
                    vita2d_texture_set_filters(extra.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
                }
                extraAtlases[ap] = std::move(extra);
                ait = extraAtlases.find(ap);
            }
            if (ait != extraAtlases.end() && ait->second.tex) return &ait->second;
        }
        return &atlas;
    }

    std::string resolveAnimPrefix(const std::string &stateName) const {
        auto it = def.anims.find(stateName);
        if (it != def.anims.end()) {
            std::string found = atlas.findBestPrefix(it->second.prefix);
            if (!found.empty()) return found;
        }
        const char *fallbacks[9][5] = {
            {"idle", "Idle", "BF idle dance", "GF Dancing Beat", "danceLeft"},
            {"singLEFT", "Left", "BF NOTE LEFT", "singLEFT", "LEFT NOTE"},
            {"singDOWN", "Down", "BF NOTE DOWN", "singDOWN", "DOWN NOTE"},
            {"singUP", "Up", "BF NOTE UP", "singUP", "UP NOTE"},
            {"singRIGHT", "Right", "BF NOTE RIGHT", "singRIGHT", "RIGHT NOTE"},
            {"singLEFTmiss", "Left Miss", "BF NOTE LEFT MISS", "Left", "singLEFT"},
            {"singDOWNmiss", "Down Miss", "BF NOTE DOWN MISS", "Down", "singDOWN"},
            {"singUPmiss", "Up Miss", "BF NOTE UP MISS", "Up", "singUP"},
            {"scared", "Scared", "BF idle shaking", "Fear", "GF FEAR"}
        };
        for (int r = 0; r < 9; r++) {
            if (stateName.find(fallbacks[r][0]) == 0) {
                for (int c = 1; c < 5; c++) {
                    std::string f = atlas.findBestPrefix(fallbacks[r][c]);
                    if (!f.empty()) return f;
                }
            }
        }
        if (!atlas.anims.empty()) return atlas.anims.begin()->first;
        return "";
    }

    void playAnim(const std::string &stateName, float holdMs = 450.0f, bool loop = false, bool forceRestart = false) {
        if (forceRestart || currentState != stateName) {
            currentState = stateName;
            animTimer = 0.0f;
        }
        holdTimer = holdMs;
        loopCurrent = loop;
    }

    void onBeat(bool isGf = false) {
        if (holdTimer <= 0.0f) {
            loopCurrent = true;
            if (def.id == "pico-speaker") {
                currentState = "idle";
                return;
            }
            if (isGf) {
                gfDanceDir = 1 - gfDanceDir;
                currentState = "idle";
                animTimer = (gfDanceDir == 0) ? 0.0f : (15.0f / 24.0f) * 1000.0f;
            } else {
                currentState = "idle";
                animTimer = 0.0f;
            }
        }
    }

    void update(float dtMs) {
        animTimer += dtMs;
        if (holdTimer > 0.0f) {
            holdTimer -= dtMs;
            if (holdTimer <= 0.0f) {
                currentState = "idle";
                animTimer = 0.0f;
                loopCurrent = true;
            }
        }
    }

    // Disegna il personaggio usando esattamente la formula di BaseCharacter.hx di V-Slice!
    void drawVSlice(float stageFootX, float stageFootY, float camFocusX, float camFocusY, float camZoom, bool isPlayerSlot, float scrollX = 1.0f, float scrollY = 1.0f) {
        if (!loaded) return;
        SparrowAtlas *activeAtlas = getAtlasForState(currentState);
        std::string curPref;
        auto it = def.anims.find(currentState);
        if (it != def.anims.end()) {
            curPref = activeAtlas->findBestPrefix(it->second.prefix);
        }
        if (curPref.empty()) {
            activeAtlas = &atlas;
            curPref = resolveAnimPrefix(currentState);
        }
        if (curPref.empty()) return;

        float animOffX = 0.0f, animOffY = 0.0f;
        if (it != def.anims.end()) {
            animOffX = it->second.offsetX;
            animOffY = it->second.offsetY;
        }
        if (def.id == "spirit" && currentState == "singDOWN") {
            animOffX = 410.0f;
            animOffY = 410.0f;
        }

        // In V-Slice stageFootX/Y è il centro-basso (piedi) del personaggio
        float worldTopLeftX = stageFootX - (baseFrameW * 0.5f) + def.offsetX - animOffX;
        float worldTopLeftY = stageFootY - baseFrameH + def.offsetY - animOffY;

        float screenX, screenY;
        worldToVitaScreen(worldTopLeftX, worldTopLeftY, camFocusX, camFocusY, scrollX, scrollY, camZoom, screenX, screenY);

        float finalScale = def.scale * camZoom * VITA_VIEW_SCALE;
        // In V-Slice un personaggio nello slot player (BF) inverte flipX rispetto al default
        bool finalFlip = isPlayerSlot ? (!def.flipX) : def.flipX;

        int frame = (int)((animTimer / 1000.0f) * 24.0f);
        if (def.id == "pico-speaker") {
            // L'atlas pico-speaker e' campionato con step=2 (12 FPS); in idle salta i frame 0-1 (sparo a destra)
            frame = (int)((animTimer / 1000.0f) * 12.0f);
            if (currentState == "idle") {
                auto itA = activeAtlas->anims.find(curPref);
                int total = (itA != activeAtlas->anims.end()) ? (int)itA->second.size() : 0;
                if (total > 2) {
                    frame = 2 + (frame % (total - 2));
                }
            }
        }
        activeAtlas->drawFrame(curPref, frame, screenX, screenY, finalScale, finalScale, finalFlip, loopCurrent);
    }
};

struct LoadedStageProp {
    StagePropDef def;
    vita2d_texture *tex = nullptr;
    SparrowAtlas atlas;
    bool isAtlas = false;
    bool ownsTex = true;
    bool visible = true;
    float alpha = 1.0f;
    unsigned int tint = 0xFFFFFFFF;
};

struct DynamicStage {
    StageDef def;
    std::vector<LoadedStageProp> props;

    void unload() {
        for (auto &p : props) {
            if (p.ownsTex) {
                if (p.tex) vita2d_free_texture(p.tex);
                if (p.isAtlas) p.atlas.free();
            }
        }
        props.clear();
    }

    LoadedStageProp* findPropByAsset(const std::string &needle) {
        for (auto &p : props) {
            if (p.def.assetPath.find(needle) != std::string::npos) return &p;
        }
        return nullptr;
    }

    bool load(const std::string &stageId) {
        unload();
        if (!loadStageDef(stageId, def)) return false;

        bool keepHidden = (stageId == "sserafim");
        std::map<std::string, size_t> sharedBaseIdx;
        for (const auto &sp : def.props) {
            if (!keepHidden && sp.alpha < 0.15f) continue;
            if (!sp.assetPath.empty() && sp.assetPath[0] == '#') continue;
            std::string base = resolveImageBase(sp.assetPath, def.directory);
            if (base.empty()) continue;

            LoadedStageProp lp;
            lp.def = sp;
            lp.alpha = sp.alpha;
            lp.visible = true;
            if (keepHidden) {
                if (sp.assetPath.find("cutscene/") != std::string::npos || sp.assetPath == "truck-door") {
                    lp.visible = false;
                }
            }
            auto itSh = sharedBaseIdx.find(base);
            if (itSh != sharedBaseIdx.end()) {
                const LoadedStageProp &orig = props[itSh->second];
                lp.tex = orig.tex;
                lp.atlas = orig.atlas;
                lp.isAtlas = orig.isAtlas;
                lp.ownsTex = false;
                props.push_back(lp);
                continue;
            }
            bool ok = false;
            if (fileExists(base + ".xml")) {
                lp.isAtlas = lp.atlas.load((base + ".png").c_str(), (base + ".xml").c_str());
                ok = lp.isAtlas;
            } else if (fileExists(base + ".txt")) {
                lp.isAtlas = lp.atlas.load((base + ".png").c_str(), (base + ".txt").c_str());
                ok = lp.isAtlas;
            } else {
                lp.tex = loadPngVfs(base + ".png");
                ok = (lp.tex != nullptr);
            }
            if (ok) {
                sharedBaseIdx[base] = props.size();
                props.push_back(lp);
            }
        }
        if (stageId == "sserafim") {
            for (auto &lp : props) {
                if (lp.def.assetPath == "floor") {
                    lp.def.alpha = 1.0f;
                    lp.alpha = 1.0f;
                    lp.def.zIndex = 11;
                    lp.def.posX = -1800.0f;
                    lp.def.posY = 520.0f;
                    lp.def.scrollX = 0.93f;
                    lp.def.scrollY = 0.93f;
                    lp.def.scaleX = 5.5f;
                    lp.def.scaleY = 4.2f;
                }
            }
        }
        std::stable_sort(props.begin(), props.end(), [](const LoadedStageProp &a, const LoadedStageProp &b) {
            return a.def.zIndex < b.def.zIndex;
        });
        return !props.empty();
    }

    void drawLayerRange(int minZ, int maxZ, float camFocusX, float camFocusY, float camZoom, float animTimerMs) {
        int frame = (int)((animTimerMs / 1000.0f) * 24.0f);
        for (auto &p : props) {
            if (!p.visible || p.alpha <= 0.01f) continue;
            if (p.def.zIndex < minZ || p.def.zIndex >= maxZ) continue;
            float sx, sy;
            worldToVitaScreen(p.def.posX, p.def.posY, camFocusX, camFocusY, p.def.scrollX, p.def.scrollY, camZoom, sx, sy);
            float scaleX = p.def.scaleX * camZoom * VITA_VIEW_SCALE;
            float scaleY = p.def.scaleY * camZoom * VITA_VIEW_SCALE;
            unsigned int aByte = (unsigned int)(std::max(0.0f, std::min(1.0f, p.alpha)) * 255.0f);
            unsigned int col = (p.tint & 0x00FFFFFFu) | (aByte << 24);

            if (p.isAtlas) {
                std::string pref = p.atlas.findBestPrefix(p.def.idlePrefix);
                if (pref.empty() && !p.atlas.anims.empty()) pref = p.atlas.anims.begin()->first;
                p.atlas.drawFrame(pref, frame, sx, sy, scaleX, scaleY, false, true, col);
            } else if (p.tex) {
                if (col == 0xFFFFFFFFu) vita2d_draw_texture_scale(p.tex, sx, sy, scaleX, scaleY);
                else vita2d_draw_texture_tint_scale(p.tex, sx, sy, scaleX, scaleY, col);
            }
        }
    }
};

struct RatingPopup {
    int ratingType;
    int comboVal;
    float x, y;
    float vy;
    float alpha;
};



struct VideoCutscenePlayer {
    FILE *fp = nullptr;
    uint32_t fps = 20;
    uint32_t frameCount = 0;
    std::vector<std::pair<uint32_t, uint32_t>> index;
    int curFrameIdx = -1;
    vita2d_texture *curTex = nullptr;
    float elapsedMs = 0.0f;
    bool active = false;
    GameState nextState = GameState::GAMEPLAY;

    void close() {
        if (curTex) { vita2d_wait_rendering_done(); vita2d_free_texture(curTex); curTex = nullptr; }
        if (fp) { fclose(fp); fp = nullptr; }
        index.clear();
        curFrameIdx = -1;
        elapsedMs = 0.0f;
        active = false;
    }

    bool open(const std::string &vvidPath, GameState afterState) {
        close();
        std::string resolvedVvid = g_modManager.ResolveAssetPath(vvidPath);
        fp = fopen(resolvedVvid.c_str(), "rb");
        if (!fp) return false;
        char magic[4];
        if (fread(magic, 1, 4, fp) != 4 || memcmp(magic, "VVID", 4) != 0) { close(); return false; }
        if (fread(&fps, 4, 1, fp) != 1 || fread(&frameCount, 4, 1, fp) != 1 || frameCount == 0) { close(); return false; }
        index.resize(frameCount);
        for (uint32_t i = 0; i < frameCount; i++) {
            uint32_t off = 0, sz = 0;
            if (fread(&off, 4, 1, fp) != 1 || fread(&sz, 4, 1, fp) != 1) { close(); return false; }
            index[i] = {off, sz};
        }
        nextState = afterState;
        elapsedMs = 0.0f;
        curFrameIdx = -1;
        active = true;
        return true;
    }

    bool update(float dtMs) {
        if (!active || !fp) return false;
        elapsedMs += dtMs;
        int target = (int)((elapsedMs / 1000.0f) * (float)fps);
        if (target >= (int)frameCount) return false;
        if (target != curFrameIdx) {
            curFrameIdx = target;
            uint32_t off = index[target].first;
            uint32_t sz  = index[target].second;
            std::vector<unsigned char> buf(sz);
            fseek(fp, (long)off, SEEK_SET);
            if (fread(buf.data(), 1, sz, fp) == sz) {
                vita2d_texture *nt = vita2d_load_JPEG_buffer(buf.data(), sz);
                if (nt) {
                    if (curTex) { vita2d_wait_rendering_done(); vita2d_free_texture(curTex); }
                    curTex = nt;
                    vita2d_texture_set_filters(curTex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
                }
            }
        }
        return true;
    }

    void draw() const {
        if (!curTex) return;
        float w = (float)vita2d_texture_get_width(curTex);
        float h = (float)vita2d_texture_get_height(curTex);
        if (w > 0 && h > 0) vita2d_draw_texture_scale(curTex, 0.0f, 0.0f, 960.0f / w, 544.0f / h);
    }
};

struct ResultsScreenAssets {
    bool loaded = false;
    std::string rankName = "GOOD";
    bool isPico = false;
    int finalPct = 0;
    int totalNotes = 0;
    bool newHighscore = false;

    vita2d_texture *tex_topBar = nullptr;
    vita2d_texture *tex_diff = nullptr;
    vita2d_texture *tex_rankScroll = nullptr;
    vita2d_texture *tex_rankText = nullptr;
    vita2d_texture *tex_clearText = nullptr;
    vita2d_texture *tex_clearTextSmall = nullptr;

    SparrowAtlas at_resultsTitle;
    SparrowAtlas at_soundSystem;
    SparrowAtlas at_ratingsPopin;
    SparrowAtlas at_scorePopin;
    SparrowAtlas at_highscoreNew;
    SparrowAtlas at_tallieNum;
    SparrowAtlas at_scoreDigits;
    SparrowAtlas at_clearNumL;
    SparrowAtlas at_clearNumR;
    SparrowAtlas at_clearNumSmall;

    SparrowAtlas at_charPrimary;
    SparrowAtlas at_charSecondary;
    int primaryLoopFrame = 0;
    int secondaryLoopFrame = 0;
    float secondaryDelaySec = 0.0f;
    int lastTickPct = -1;
    float lastTickMs = -100.0f;
    bool pctConfirmed = false;
    bool rankRevealTriggered = false;
    std::string rankInSfxPath = "";
    std::string rankVoiceSfxPath = "";
    bool introMusicActive = false;
    float introMusicTimerSec = 0.0f;
    float introMusicDurSec = 0.0f;

    void freeAll() {
        auto ftex = [](vita2d_texture *&t) { if (t) { vita2d_free_texture(t); t = nullptr; } };
        ftex(tex_topBar);
        ftex(tex_diff);
        ftex(tex_rankScroll);
        ftex(tex_rankText);
        ftex(tex_clearText);
        ftex(tex_clearTextSmall);
        at_resultsTitle.free();
        at_soundSystem.free();
        at_ratingsPopin.free();
        at_scorePopin.free();
        at_highscoreNew.free();
        at_tallieNum.free();
        at_scoreDigits.free();
        at_clearNumL.free();
        at_clearNumR.free();
        at_clearNumSmall.free();
        at_charPrimary.free();
        at_charSecondary.free();
        loaded = false;
    }

    void load(const std::string &root, const std::string &diffKey, const std::string &playerId, int pct, int totNotes, bool isNewHS) {
        freeAll();
        finalPct = std::max(0, std::min(100, pct));
        totalNotes = totNotes;
        newHighscore = isNewHS;
        isPico = (playerId.find("pico") != std::string::npos);

        if (finalPct >= 100) rankName = "PERFECT";
        else if (finalPct >= 90) rankName = "EXCELLENT";
        else if (finalPct >= 80) rankName = "GREAT";
        else if (finalPct >= 60) rankName = "GOOD";
        else rankName = "LOSS";

        std::string base = root + "/shared/images/resultScreen/";
        auto loadTex = [&](const std::string &rel) -> vita2d_texture* {
            std::string full = base + rel;
            return fileExists(full) ? loadPngVfs(full) : nullptr;
        };
        auto loadAt = [&](SparrowAtlas &at, const std::string &relNoExt) {
            std::string pPng = base + relNoExt + ".png";
            std::string pXml = base + relNoExt + ".xml";
            if (fileExists(pPng) && fileExists(pXml)) {
                at.load(pPng.c_str(), pXml.c_str());
                if (at.tex) vita2d_texture_set_filters(at.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            }
        };

        tex_topBar         = loadTex("topBarBlack.png");
        tex_diff           = loadTex("diff_" + diffKey + ".png");
        if (!tex_diff) tex_diff = loadTex("diff_normal.png");
        tex_rankScroll     = loadTex("rankText/rankScroll" + rankName + ".png");
        tex_rankText       = loadTex("rankText/rankText" + rankName + ".png");
        tex_clearText      = loadTex("clearPercent/clearPercentText.png");
        tex_clearTextSmall = loadTex("clearPercent/clearPercentTextSmall.png");

        loadAt(at_resultsTitle, "results");
        loadAt(at_soundSystem,  "soundSystem");
        loadAt(at_ratingsPopin, "ratingsPopin");
        loadAt(at_scorePopin,   "scorePopin");
        loadAt(at_highscoreNew, "highscoreNew");
        loadAt(at_tallieNum,    "tallieNumber");
        loadAt(at_scoreDigits,  "score-digital-numbers");
        loadAt(at_clearNumL,    "clearPercent/clearPercentNumberLeft");
        loadAt(at_clearNumR,    "clearPercent/clearPercentNumberRight");
        loadAt(at_clearNumSmall,"clearPercent/clearPercentNumberSmall");

        primaryLoopFrame = 0;
        secondaryLoopFrame = 0;
        secondaryDelaySec = 0.0f;
        if (isPico) {
            if (rankName == "PERFECT") loadAt(at_charPrimary, "results-pico/resultsPERFECT");
            else if (rankName == "EXCELLENT" || rankName == "GREAT") loadAt(at_charPrimary, "results-pico/resultsGREAT");
            else if (rankName == "GOOD") loadAt(at_charPrimary, "results-pico/resultsGOOD");
            else loadAt(at_charPrimary, "results-pico/resultsSHIT");
        } else {
            if (rankName == "PERFECT") {
                loadAt(at_charPrimary,   "results-bf/resultsPERFECT/bed");
                loadAt(at_charSecondary, "results-bf/resultsPERFECT/hearts");
                secondaryDelaySec = 4.41f;
            } else if (rankName == "EXCELLENT") {
                loadAt(at_charPrimary,   "results-bf/resultsEXCELLENT");
                primaryLoopFrame = 29;
            } else if (rankName == "GREAT") {
                loadAt(at_charSecondary, "results-bf/resultsGREAT/gf");
                loadAt(at_charPrimary,   "results-bf/resultsGREAT/bf");
                secondaryDelaySec = 0.25f;
            } else if (rankName == "GOOD") {
                loadAt(at_charSecondary, "results-bf/resultsGOOD/resultGirlfriendGOOD");
                loadAt(at_charPrimary,   "results-bf/resultsGOOD/bf");
                primaryLoopFrame = 14;
                secondaryLoopFrame = 9;
                secondaryDelaySec = 0.91f;
            } else {
                loadAt(at_charPrimary,   "results-bf/resultsSHIT");
            }
        }
        lastTickPct = -1;
        lastTickMs = -100.0f;
        pctConfirmed = false;
        rankRevealTriggered = false;
        std::string rLow = rankName;
        for (char &c : rLow) c = (char)tolower(c);
        rankVoiceSfxPath = root + "/sounds/ranks/" + rLow + ".ogg";
        if (rankName == "LOSS") rankInSfxPath = root + "/sounds/ranks/rankinbad.ogg";
        else if (rankName == "PERFECT") rankInSfxPath = root + "/sounds/ranks/rankinperfect.ogg";
        else rankInSfxPath = root + "/sounds/ranks/rankinnormal.ogg";
        loaded = true;
    }

    std::string getIntroMusicPath(const std::string &root) const {
        std::string folder = "resultsNORMAL";
        if (rankName == "PERFECT") folder = "resultsPERFECT";
        else if (rankName == "EXCELLENT") folder = "resultsEXCELLENT";
        else if (rankName == "LOSS") folder = "resultsSHIT";
        if (isPico) {
            std::string pPico = root + "/shared/music/" + folder + "-pico/" + folder + "-pico-intro.ogg";
            if (fileExists(pPico)) return pPico;
        }
        std::string pStd = root + "/shared/music/" + folder + "/" + folder + "-intro.ogg";
        if (fileExists(pStd)) return pStd;
        return "";
    }

    std::string getMusicPath(const std::string &root) const {
        std::string folder = "resultsNORMAL";
        if (rankName == "PERFECT") folder = "resultsPERFECT";
        else if (rankName == "EXCELLENT") folder = "resultsEXCELLENT";
        else if (rankName == "LOSS") folder = "resultsSHIT";

        if (isPico) {
            std::string pPico = root + "/shared/music/" + folder + "-pico/" + folder + "-pico.ogg";
            if (fileExists(pPico)) return pPico;
        }
        std::string pStd = root + "/shared/music/" + folder + "/" + folder + ".ogg";
        if (fileExists(pStd)) return pStd;
        return "app0:/assets/sounds/freakyMenu.ogg";
    }

    static void drawIntroLoopAtlas(SparrowAtlas &at, float timeMs, float centerX, float bottomY, float maxW, float maxH, int loopFrame = 0, float animFps = 14.0f) {
        if (at.anims.empty() || timeMs < 0.0f) return;
        std::string introPref = "";
        std::string loopPref = "";
        for (const auto &kv : at.anims) {
            std::string low = kv.first;
            for (char &c : low) c = (char)tolower(c);
            if (low == "intro" || low == "intro 2") {
                if (introPref.empty() || low == "intro") introPref = kv.first;
            } else if (low.find("loop") != std::string::npos) {
                loopPref = kv.first;
            }
        }
        std::string chosenPref = at.anims.begin()->first;
        int rawFrame = (int)((timeMs / 1000.0f) * animFps);
        int frame = rawFrame;
        bool loop = true;
        if (!introPref.empty() && !loopPref.empty()) {
            int introCount = (int)at.anims[introPref].size();
            if (rawFrame < introCount) {
                chosenPref = introPref;
                frame = rawFrame;
                loop = false;
            } else {
                chosenPref = loopPref;
                frame = rawFrame - introCount;
                loop = true;
            }
        } else if (!loopPref.empty()) {
            chosenPref = loopPref;
            loop = true;
        } else {
            int total = (int)at.anims[chosenPref].size();
            if (loopFrame > 0 && loopFrame < total) {
                if (rawFrame < total) frame = rawFrame;
                else frame = loopFrame + ((rawFrame - loopFrame) % (total - loopFrame));
                loop = false;
            }
        }
        const SubTexture *st = at.getFrame(chosenPref, 0, true);
        float fw = st ? std::max(1.0f, (float)(st->frameW > 0 ? st->frameW : st->w)) : 400.0f;
        float fh = st ? std::max(1.0f, (float)(st->frameH > 0 ? st->frameH : st->h)) : 400.0f;
        float sc = std::min(maxW / fw, maxH / fh);
        float dx = centerX - (fw * sc) * 0.5f;
        float dy = bottomY - (fh * sc);
        at.drawFrame(chosenPref, frame, dx, dy, sc, sc, false, loop);
    }

    void drawTallieNumber(int val, float x, float y, float scale, unsigned int tint = 0xFFFFFFFF) {
        if (at_tallieNum.anims.empty()) return;
        std::string s = std::to_string(std::max(0, val));
        float cx = x;
        for (char c : s) {
            std::string pref = std::string(1, c) + " small";
            const SubTexture *st = at_tallieNum.getFrame(pref, 0, false);
            float adv = st ? ((float)st->w + 5.0f) * scale : (30.0f * scale);
            float fx = st ? (cx + st->frameX * scale) : cx;
            float fy = st ? (y  + st->frameY * scale) : y;
            at_tallieNum.drawFrame(pref, 0, fx, fy, scale, scale, false, false, tint);
            cx += adv;
        }
    }

    void drawDigitalScore(int val, float x, float y, float targetH) {
        if (at_scoreDigits.anims.empty()) return;
        const char *dNames[10] = {
            "ZERO DIGITAL","ONE DIGITAL","TWO DIGITAL","THREE DIGITAL","FOUR DIGITAL",
            "FIVE DIGITAL","SIX DIGITAL","SEVEN DIGITAL","EIGHT DIGITAL","NINE DIGITAL"
        };
        const SubTexture *refSt = at_scoreDigits.getFrame("ZERO DIGITAL", 0, false);
        float refH = refSt ? std::max(1.0f, (float)refSt->h) : 70.0f;
        float refW = refSt ? std::max(1.0f, (float)refSt->w) : 48.0f;
        float sc = targetH / refH;
        float step = (refW + 4.0f) * sc;

        std::string s = std::to_string(std::max(0, val));
        int totalSlots = 10;
        int pad = std::max(0, totalSlots - (int)s.size());
        for (int i = 0; i < totalSlots; i++) {
            bool isDisabled = (i < pad);
            std::string pref = "DISABLED";
            if (!isDisabled) {
                int d = s[i - pad] - '0';
                if (d < 0 || d > 9) d = 0;
                pref = dNames[d];
            }
            const SubTexture *st = at_scoreDigits.getFrame(pref, 0, false);
            float fx = x + i * step + (st ? st->frameX * sc : 0.0f);
            float fy = y + (st ? st->frameY * sc : 0.0f);
            unsigned int col = isDisabled ? RGBA8(85, 130, 255, 255) : RGBA8(135, 255, 255, 255);
            at_scoreDigits.drawFrame(pref, 0, fx, fy, sc, sc, false, false, col);
        }
    }

    static void drawAnchored(SparrowAtlas &at, const std::string &pref, int frame, float visX, float visY, float scale, bool loop) {
        if (at.anims.empty()) return;
        const SubTexture *refSt = at.getFrame(pref, 9999, false);
        float ax = refSt ? (visX + refSt->frameX * scale) : visX;
        float ay = refSt ? (visY + refSt->frameY * scale) : visY;
        at.drawFrame(pref, frame, ax, ay, scale, scale, false, loop);
    }
};

int main(int argc, char *argv[]) {
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    sceIoMkdir("ux0:data/FNFVita", 0777);
    sceIoMkdir("ux0:data/FNFVita/songs", 0777);

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    SceCtrlData pad, old_pad{};
    SceTouchData touch, backTouch;

    vita2d_init();
    vita2d_set_clear_color(RGBA8(0, 0, 0, 255));

    g_modManager.Init();
    {
        PreBootLauncher launcher(g_modManager);
        launcher.Run();
    }
    vita2d_pgf *font = vita2d_load_default_pgf();
    vita2d_font *pixelFont = nullptr;
    {
        std::string pf = getAssetRoot() + "/fonts/pixel.otf";
        if (fileExists(pf)) pixelFont = vita2d_load_font_file(g_modManager.ResolveAssetPath(pf).c_str());
    }

    vita2d_texture *tex_menuBG      = loadPngVfs("app0:/assets/images/ui/menuBG.png");
    vita2d_texture *tex_menuMagenta = loadPngVfs("app0:/assets/images/ui/menuBGMagenta.png");
    vita2d_texture *tex_menuDesat   = loadPngVfs("app0:/assets/images/ui/menuDesat.png");
    vita2d_texture *tex_pinkBack    = loadPngVfs("app0:/assets/images/ui/freeplay/pinkBack.png");
    vita2d_texture *tex_fpWeek1     = loadPngVfs("app0:/assets/images/ui/freeplay/freeplayBGweek1-bf.png");
    vita2d_texture *tex_fpDiff[4]   = {
        loadPngVfs("app0:/assets/images/ui/freeplay/freeplayeasy.png"),
        loadPngVfs("app0:/assets/images/ui/freeplay/freeplaynormal.png"),
        loadPngVfs("app0:/assets/images/ui/freeplay/freeplayhard.png"),
        nullptr
    };
    SparrowAtlas atlas_fpDiffNightmare;
    vita2d_texture *tex_abotSpeaker = nullptr;
    vita2d_texture *tex_abotStereoBG = nullptr;
    SparrowAtlas atlas_abotViz;
    int blazinPunchToggle = 0;

    vita2d_texture *tex_ratings[4] = {
        loadPngVfs("app0:/assets/images/ui/sick.png"),
        loadPngVfs("app0:/assets/images/ui/good.png"),
        loadPngVfs("app0:/assets/images/ui/bad.png"),
        loadPngVfs("app0:/assets/images/ui/shit.png")
    };
    vita2d_texture *tex_nums[10];
    for (int i = 0; i < 10; i++) {
        char path[64];
        snprintf(path, sizeof(path), "app0:/assets/images/ui/num%d.png", i);
        tex_nums[i] = loadPngVfs(path);
    }

    // Atlas dedicato per l'animazione classica di Game Over ("BF dies" / "BF Dead Loop")
    SparrowAtlas atlas_bfDeath;
    atlas_bfDeath.load("app0:/assets/images/BOYFRIEND.png", "app0:/assets/images/BOYFRIEND.xml");

    std::map<std::string, vita2d_texture*> iconCache;
    auto getCharIcon = [&](const std::string &charId) -> vita2d_texture* {
        if (iconCache.count(charId)) return iconCache[charId];

        std::string key = charId;
        if (key == "bf-pixel") key = "bf-pixel";
        else if (key.find("bf") == 0) key = "bf";
        else if (key.find("gf") == 0) key = "gf";
        else if (key.find("spooky") == 0) key = "spooky";
        else if (key.find("pico") == 0) key = "pico";
        else if (key.find("mom") == 0) key = "mom";
        else if (key.find("parents") == 0) key = "parents-christmas";
        else if (key.find("monster") == 0) key = "monster";
        else if (key.find("senpai-angry") == 0) key = "senpai-angry";
        else if (key.find("senpai") == 0) key = "senpai";
        else if (key.find("spirit") == 0) key = "spirit";
        else if (key.find("tankman") == 0) key = "tankman";
        else if (key.find("darnell") == 0) key = "darnell";
        else if (key.find("sserafim-") == 0) key = key.substr(9);

        std::string root = getAssetRoot();
        std::vector<std::string> paths = {
            root + "/images/icons/icon-" + charId + ".png",
            root + "/shared/images/icons/icon-" + charId + ".png",
            root + "/images/icons/icon-" + key + ".png",
            root + "/shared/images/icons/icon-" + key + ".png",
            "app0:/assets/images/ui/icons/icon-" + key + ".png",
            "app0:/assets/images/ui/icon-" + key + ".png",
            "app0:/assets/images/ui/icon-dad.png"
        };
        for (const auto &p : paths) {
            if (fileExists(p)) {
                vita2d_texture *t = loadPngVfs(p);
                if (t) {
                    iconCache[charId] = t;
                    return t;
                }
            }
        }
        return nullptr;
    };

    AlphabetRenderer alphabet;
    alphabet.load("app0:/assets/images/ui/alphabet.png", "app0:/assets/images/ui/alphabet.xml");

    SparrowAtlas atlas_notes, atlas_notesPixel, atlas_dlgPixel, atlas_dlgMad, atlas_dlgEvil, atlas_logo, atlas_gfTitle;
    SparrowAtlas atlas_portSenpai, atlas_portSenpaiAngry, atlas_portBF;
    SparrowAtlas atlas_storyArrows, atlas_backBtn;
    SparrowAtlas atlas_fpCapsule, atlas_fpHighscore, atlas_fpRanks, atlas_fpStars, atlas_fpBigNums;
    std::map<std::string, int> songHighScores;
    std::map<std::string, int> songClearPct;
    float fpDispScore = 0.0f, fpDispPct = 0.0f;
    float fpArrowLTimer = 0.0f, fpArrowRTimer = 0.0f;
    std::string djState = "Intro";
    float djStateTimer = 0.0f, djAfkTimer = 0.0f;
    float fpIntroTimer = 0.0f;
    bool wasInFreeplay = false;
    int fpPreviewSongIdx = -1;
    float fpPreviewDelay = 0.0f;
    bool fpPlayingPreview = false;
    float storyScrollY = 0.0f;
    float storyDispScore = 0.0f;
    float storyArrowLTimer = 0.0f, storyArrowRTimer = 0.0f;
    bool backPending = false;
    float backAnimTimer = 0.0f;
    GameState backTargetState = GameState::MAIN_MENU;
    std::map<std::string, int> weekHighScores;
    vita2d_texture *tex_handTextbox = nullptr;
    atlas_notes.load("app0:/assets/images/NOTE_assets.png", "app0:/assets/images/NOTE_assets.xml");
    {
        std::string pui = getAssetRoot() + "/week6/images/weeb/pixelUI/";
        if (fileExists(pui + "arrows-pixels.png") && fileExists(pui + "arrows-pixels.xml"))
            atlas_notesPixel.load((pui + "arrows-pixels.png").c_str(), (pui + "arrows-pixels.xml").c_str());
        if (fileExists(pui + "dialogueBox-pixel.png") && fileExists(pui + "dialogueBox-pixel.xml"))
            atlas_dlgPixel.load((pui + "dialogueBox-pixel.png").c_str(), (pui + "dialogueBox-pixel.xml").c_str());
        if (fileExists(pui + "dialogueBox-senpaiMad.png") && fileExists(pui + "dialogueBox-senpaiMad.xml"))
            atlas_dlgMad.load((pui + "dialogueBox-senpaiMad.png").c_str(), (pui + "dialogueBox-senpaiMad.xml").c_str());
        if (fileExists(pui + "dialogueBox-evil.png") && fileExists(pui + "dialogueBox-evil.xml"))
            atlas_dlgEvil.load((pui + "dialogueBox-evil.png").c_str(), (pui + "dialogueBox-evil.xml").c_str());
        if (fileExists(pui + "hand_textbox.png"))
            tex_handTextbox = loadPngVfs(pui + "hand_textbox.png");
        std::string wb = getAssetRoot() + "/week6/images/weeb/";
        if (fileExists(wb + "portrait-senpai.png") && fileExists(wb + "portrait-senpai.xml"))
            atlas_portSenpai.load((wb + "portrait-senpai.png").c_str(), (wb + "portrait-senpai.xml").c_str());
        if (fileExists(wb + "portrait-senpai-angry.png") && fileExists(wb + "portrait-senpai-angry.xml"))
            atlas_portSenpaiAngry.load((wb + "portrait-senpai-angry.png").c_str(), (wb + "portrait-senpai-angry.xml").c_str());
        if (fileExists(wb + "portrait-boyfriend.png") && fileExists(wb + "portrait-boyfriend.xml"))
            atlas_portBF.load((wb + "portrait-boyfriend.png").c_str(), (wb + "portrait-boyfriend.xml").c_str());
        std::string sa = getAssetRoot() + "/images/storymenu/ui/arrows";
        if (fileExists(sa + ".png") && fileExists(sa + ".xml"))
            atlas_storyArrows.load((sa + ".png").c_str(), (sa + ".xml").c_str());
        std::string bb = getAssetRoot() + "/images/backButton";
        if (fileExists(bb + ".png") && fileExists(bb + ".xml"))
            atlas_backBtn.load((bb + ".png").c_str(), (bb + ".xml").c_str());
        std::string fp = getAssetRoot() + "/images/freeplay/";
        if (fileExists(fp + "freeplayCapsule/capsule/freeplayCapsule.png") && fileExists(fp + "freeplayCapsule/capsule/freeplayCapsule.xml"))
            atlas_fpCapsule.load((fp + "freeplayCapsule/capsule/freeplayCapsule.png").c_str(), (fp + "freeplayCapsule/capsule/freeplayCapsule.xml").c_str());
        if (fileExists(fp + "highscore.png") && fileExists(fp + "highscore.xml"))
            atlas_fpHighscore.load((fp + "highscore.png").c_str(), (fp + "highscore.xml").c_str());
        if (fileExists(fp + "rankbadges.png") && fileExists(fp + "rankbadges.xml"))
            atlas_fpRanks.load((fp + "rankbadges.png").c_str(), (fp + "rankbadges.xml").c_str());
        if (fileExists(fp + "freeplayStars.png") && fileExists(fp + "freeplayStars.xml"))
            atlas_fpStars.load((fp + "freeplayStars.png").c_str(), (fp + "freeplayStars.xml").c_str());
        if (fileExists(fp + "freeplayCapsule/bignumbers.png") && fileExists(fp + "freeplayCapsule/bignumbers.xml"))
            atlas_fpBigNums.load((fp + "freeplayCapsule/bignumbers.png").c_str(), (fp + "freeplayCapsule/bignumbers.xml").c_str());
        if (fileExists(fp + "freeplayerect.png"))
            tex_fpDiff[3] = loadPngVfs(fp + "freeplayerect.png");
        if (fileExists(fp + "freeplaynightmare.png") && fileExists(fp + "freeplaynightmare.xml"))
            atlas_fpDiffNightmare.load((fp + "freeplaynightmare.png").c_str(), (fp + "freeplaynightmare.xml").c_str());
        std::string abDir = getAssetRoot() + "/shared/images/characters/abot/";
        if (fileExists(abDir + "abotSpeaker.png")) tex_abotSpeaker = loadPngVfs(abDir + "abotSpeaker.png");
        if (fileExists(abDir + "stereoBG.png"))    tex_abotStereoBG = loadPngVfs(abDir + "stereoBG.png");
        if (fileExists(abDir + "aBotViz.png") && fileExists(abDir + "aBotViz.xml"))
            atlas_abotViz.load((abDir + "aBotViz.png").c_str(), (abDir + "aBotViz.xml").c_str());
    }
    atlas_logo.load("app0:/assets/images/ui/logoBumpin.png", "app0:/assets/images/ui/logoBumpin.xml");
    atlas_gfTitle.load("app0:/assets/images/ui/gfDanceTitle.png", "app0:/assets/images/ui/gfDanceTitle.xml");

    SparrowAtlas atlas_menu[4];
    atlas_menu[0].load("app0:/assets/images/ui/mainmenu/storymode.png", "app0:/assets/images/ui/mainmenu/storymode.xml");
    atlas_menu[1].load("app0:/assets/images/ui/mainmenu/freeplay.png",  "app0:/assets/images/ui/mainmenu/freeplay.xml");
    atlas_menu[2].load("app0:/assets/images/ui/mainmenu/options.png",   "app0:/assets/images/ui/mainmenu/options.xml");
    atlas_menu[3].load("app0:/assets/images/ui/mainmenu/credits.png",   "app0:/assets/images/ui/mainmenu/credits.xml");
    const char *menuIdleNames[4] = {"storymode idle", "freeplay idle", "options idle", "credits idle"};
    const char *menuSelNames[4]  = {"storymode selected", "freeplay selected", "options selected", "credits selected"};

    // Carica DJ Boyfriend del Freeplay se presente
    SparrowAtlas atlas_fpDJ;
    std::string fpDjPath = getAssetRoot() + "/images/freeplay/freeplay-boyfriend";
    if (fileExists(fpDjPath + ".png") && fileExists(fpDjPath + ".xml")) {
        if (atlas_fpDJ.load((fpDjPath + ".png").c_str(), (fpDjPath + ".xml").c_str()) && atlas_fpDJ.tex) {
            vita2d_texture_set_filters(atlas_fpDJ.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
        }
    }

    SoundEffect sfx_intro[4], sfx_miss[3], sfx_loss, sfx_scroll, sfx_confirm, sfx_cancel, sfx_train, sfx_pixelText, sfx_textboxClick, sfx_rankIn, sfx_rankVoice, sfx_resultsEntry;
    bool hasResultsEntrySfx = false;
    sfx_intro[0].loadOgg("app0:/assets/sounds/introTHREE.ogg");
    sfx_intro[1].loadOgg("app0:/assets/sounds/introTWO.ogg");
    sfx_intro[2].loadOgg("app0:/assets/sounds/introONE.ogg");
    sfx_intro[3].loadOgg("app0:/assets/sounds/introGO.ogg");
    sfx_miss[0].loadOgg("app0:/assets/sounds/missnote1.ogg");
    sfx_miss[1].loadOgg("app0:/assets/sounds/missnote2.ogg");
    sfx_miss[2].loadOgg("app0:/assets/sounds/missnote3.ogg");
    sfx_loss.loadOgg("app0:/assets/sounds/fnf_loss_sfx.ogg");
    sfx_scroll.loadOgg("app0:/assets/sounds/scrollMenu.ogg");
    sfx_confirm.loadOgg("app0:/assets/sounds/confirmMenu.ogg");
    sfx_cancel.loadOgg("app0:/assets/sounds/cancelMenu.ogg");
    {
        std::string cs = getAssetRoot() + "/sounds/comboSound.ogg";
        if (fileExists(cs)) { sfx_resultsEntry.loadOgg(cs.c_str()); hasResultsEntrySfx = true; }
    }
    {
        std::string tp = getAssetRoot() + "/week3/sounds/train_passes.ogg";
        if (!fileExists(tp)) tp = getAssetRoot() + "/shared/sounds/train_passes.ogg";
        if (fileExists(tp)) sfx_train.loadOgg(tp.c_str());
        std::string pt = getAssetRoot() + "/week6/sounds/pixelText.ogg";
        if (fileExists(pt)) sfx_pixelText.loadOgg(pt.c_str());
        std::string tc = getAssetRoot() + "/week6/sounds/textboxClick.ogg";
        if (fileExists(tc)) sfx_textboxClick.loadOgg(tc.c_str());
    }

    // Asset opzionali per il Main Menu DDTO++ (se la mod e' attiva)
    vita2d_texture *tex_dokiScrollBG = nullptr;
    vita2d_texture *tex_dokiLeftSide = nullptr;
    SparrowAtlas atlas_dokiLogo;
    SparrowAtlas atlas_dokiMenuChar;
    {
        std::string bgP = resolveImageBase("scrollingBG", "shared");
        if (!bgP.empty() && fileExists(bgP + ".png")) {
            tex_dokiScrollBG = loadPngVfs(bgP + ".png");
            std::string lsP = resolveImageBase("Credits_LeftSide", "shared");
            if (!lsP.empty() && fileExists(lsP + ".png")) tex_dokiLeftSide = loadPngVfs(lsP + ".png");
            std::string lgP = resolveImageBase("DDLCStart_Screen_Assets", "shared");
            if (!lgP.empty() && fileExists(lgP + ".png") && fileExists(lgP + ".xml")) {
                atlas_dokiLogo.load((lgP + ".png").c_str(), (lgP + ".xml").c_str());
            }
            std::string mcP = resolveImageBase("menucharacters/dokitogetheralt", "shared");
            if (!mcP.empty() && fileExists(mcP + ".png") && fileExists(mcP + ".xml")) {
                atlas_dokiMenuChar.load((mcP + ".png").c_str(), (mcP + ".xml").c_str());
            }
        }
    }

    auto getMenuMusicPath = [&]() -> std::string {
        std::string dd = getAssetRoot() + "/music/freakyMenu-DDTO/freakyMenu-DDTO.ogg";
        if (fileExists(dd)) return dd;
        return "app0:/assets/sounds/freakyMenu.ogg";
    };

    AudioMixer mixer;
    if (SDL_Init(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec fmt{};
        fmt.freq = 44100;
        fmt.format = AUDIO_S16SYS;
        fmt.channels = 2;
        fmt.samples = 1024;
        fmt.callback = audio_mixer_callback;
        fmt.userdata = &mixer;
        if (SDL_OpenAudio(&fmt, NULL) >= 0) SDL_PauseAudio(0);
    }

    mixer.playBgm(getMenuMusicPath().c_str(), true);

    std::vector<SongEntry> songs = scanAvailableSongs();
    std::vector<WeekEntry> weeks = scanAvailableWeeks();
    int selectedSong = 0;
    int selectedWeek = 0;
    int selectedMainMenu = 0;
    const char *diffKeys[5] = {"easy", "normal", "hard", "erect", "nightmare"};
    int selectedDiff = 2;

    bool isStoryPlaylist = false;
    std::vector<std::string> storyQueue;
    int storyQueueIdx = 0;
    int storyTotalScore = 0, storyTotalSick = 0, storyTotalGood = 0, storyTotalBad = 0;
    int storyTotalShit = 0, storyTotalMisses = 0, storyTotalNotes = 0, storyMaxCombo = 0;

    GameState state = GameState::TITLE_SCREEN;
    LoadedChart chart;
    DynamicStage curStage;
    DynamicCharacter charBF, charDad, charGF;
    DynamicCharacter charYunjin, charChaewon, charEunchae;
    bool isSserafimStage = false;
    bool sserafimVis[6] = {true, false, false, false, false, true};
    bool sserafimSing[6] = {false, false, false, false, false, false};
    float sserafimDarkAmt = 0.0f, sserafimDarkTarget = 0.0f, sserafimDarkSpeed = 2.0f;
    float sserafimFlashAlpha = 0.0f, sserafimFlashSpeed = 1.0f;
    bool sserafimCoverVis = false;
    float sserafimTruckLightAlpha = 0.0f, sserafimTruckLightSpeed = 1.0f;
    float sserafimBackLightAlpha = 0.0f, sserafimBackLightSpeed = 1.0f;
    unsigned int sserafimBackLightCol = 0xFFFFFFFFu;
    bool sserafimPulseEnabled = false;
    std::vector<unsigned int> sserafimPulseCols;
    std::vector<float> sserafimPulseDurs;
    std::vector<float> sserafimPulseInts;
    float sserafimDoorRevealTimer = -1.0f;
    bool sserafimYunjinCanDance = false;
    SoundEffect sfx_doorKick1, sfx_doorKick2;
    bool hasDoorKickSfx = false;
    SparrowAtlas atlas_sserafimLip, atlas_sserafimLipYunjin;

    std::vector<DialogueLine> activeDialogue;
    int dialogueIdx = 0;
    float dialogueCharTimer = 0.0f;
    int dialogueVisibleChars = 0;
    bool isPixelStage = false;

    float uiTimer = 0.0f;
    bool titleSkipped = false;
    float flashAlpha = 0.0f;
    float fadeAlpha = 0.0f;
    float menuConfirmTimer = 0.0f;
    int titleBeat = -1;
    float logoAnimTimer = 0.0f;
    float gfTitleTimer = 0.0f;
    int gfTitleDir = 0;
    std::string menuInfoMsg = "";

    float menuBgLerpY = -15.0f;
    float menuItemScale[4] = {0.64f, 0.54f, 0.54f, 0.54f};
    float menuItemX[4]     = {275.0f, 325.0f, 325.0f, 325.0f};

    // Options (saved to ux0:data/FNFVita/options.json)
    static constexpr uint32_t BIND_NONE    = 0;
    static constexpr uint32_t BIND_REAR_Z1 = 0x10000001;
    static constexpr uint32_t BIND_REAR_Z2 = 0x10000002;
    static constexpr uint32_t BIND_REAR_Z3 = 0x10000004;
    static constexpr uint32_t BIND_REAR_Z4 = 0x10000008;

    float optVolume       = 1.0f;
    bool  optDownscroll   = true;
    bool  optRearTouch    = false;
    bool  optGhostTapping = true;
    int   optAudioOffset  = 0;
    bool  optShowFps      = false;
    uint32_t optBindPrimary[4]   = { SCE_CTRL_LEFT,   SCE_CTRL_DOWN,  SCE_CTRL_UP,       SCE_CTRL_RIGHT  };
    uint32_t optBindSecondary[4] = { SCE_CTRL_SQUARE, SCE_CTRL_CROSS, SCE_CTRL_TRIANGLE, SCE_CTRL_CIRCLE };
    int   selectedOption  = 0;
    bool  editingKeybinds = false;
    bool  waitingForBind  = false;
    bool  bindWaitRelease = false;
    int   kbRow = 0, kbCol = 0;
    int   oldBackTouchNum = 0;
    float fpsSmooth       = 60.0f;

    auto bindToName = [](uint32_t b) -> const char* {
        switch (b) {
            case BIND_NONE:         return "NONE";
            case SCE_CTRL_LEFT:     return "D-LEFT";
            case SCE_CTRL_DOWN:     return "D-DOWN";
            case SCE_CTRL_UP:       return "D-UP";
            case SCE_CTRL_RIGHT:    return "D-RIGHT";
            case SCE_CTRL_SQUARE:   return "SQUARE";
            case SCE_CTRL_CROSS:    return "CROSS";
            case SCE_CTRL_TRIANGLE: return "TRIANGLE";
            case SCE_CTRL_CIRCLE:   return "CIRCLE";
            case SCE_CTRL_LTRIGGER: return "L";
            case SCE_CTRL_RTRIGGER: return "R";
            case BIND_REAR_Z1:      return "REAR 1";
            case BIND_REAR_Z2:      return "REAR 2";
            case BIND_REAR_Z3:      return "REAR 3";
            case BIND_REAR_Z4:      return "REAR 4";
            default:                return "CUSTOM";
        }
    };

    auto isBindPressed = [](uint32_t b, const SceCtrlData &p, const SceTouchData &bt) -> bool {
        if (b == BIND_NONE) return false;
        if (b & 0x10000000u) {
            for (int i = 0; i < (int)bt.reportNum; i++) {
                float bx = (float)bt.report[i].x * 960.0f / 1920.0f;
                int z = std::max(0, std::min(3, (int)(bx / 240.0f)));
                if (b & (1u << z)) return true;
            }
            return false;
        }
        return (p.buttons & b) != 0;
    };

    auto loadOptions = [&]() {
        FILE *f = fopen("ux0:data/FNFVita/options.json", "rb");
        if (!f) return;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 0 && sz < 16384) {
            std::string buf(sz, '\0');
            fread(&buf[0], 1, sz, f);
            try {
                auto j = json::parse(buf);
                optVolume       = std::max(0.0f, std::min(1.0f, j.value("volume", 1.0f)));
                optDownscroll   = j.value("downscroll", true);
                optRearTouch    = j.value("rearTouch", false);
                optGhostTapping = j.value("ghostTapping", true);
                optAudioOffset  = std::max(-200, std::min(200, j.value("audioOffset", 0)));
                optShowFps      = j.value("showFps", false);
                if (j.contains("keybindsPrimary") && j["keybindsPrimary"].is_array() && j["keybindsPrimary"].size() == 4) {
                    for (int i = 0; i < 4; i++) optBindPrimary[i] = j["keybindsPrimary"][i].get<uint32_t>();
                }
                if (j.contains("keybindsSecondary") && j["keybindsSecondary"].is_array() && j["keybindsSecondary"].size() == 4) {
                    for (int i = 0; i < 4; i++) optBindSecondary[i] = j["keybindsSecondary"][i].get<uint32_t>();
                }
            } catch (...) {}
        }
        fclose(f);
        mixer.masterVolume = optVolume;
    };
    auto saveOptions = [&]() {
        json j;
        j["volume"]       = optVolume;
        j["downscroll"]   = optDownscroll;
        j["rearTouch"]    = optRearTouch;
        j["ghostTapping"] = optGhostTapping;
        j["audioOffset"]  = optAudioOffset;
        j["showFps"]      = optShowFps;
        j["keybindsPrimary"]   = { optBindPrimary[0], optBindPrimary[1], optBindPrimary[2], optBindPrimary[3] };
        j["keybindsSecondary"] = { optBindSecondary[0], optBindSecondary[1], optBindSecondary[2], optBindSecondary[3] };
        FILE *f = fopen("ux0:data/FNFVita/options.json", "wb");
        if (f) {
            std::string s = j.dump(2);
            fwrite(s.data(), 1, s.size(), f);
            fclose(f);
        }
    };
    loadOptions();
    float freeplayScrollY  = 0.0f;

    float countdownTimer = 0.0f;
    int countdownStep = 0;
    bool songStarted = false;
    float stageAnimTimer = 0.0f;
    bool phillyTrainMoving = false;
    float phillyTrainX = 2000.0f;
    int phillyTrainCooldown = 0;
    int phillyLightColorIdx = 0;
    float phillyLightAlpha = 1.0f;

    // Telecamera 2D nello spazio V-Slice (1280x720)
    float camFocusX = 640.0f, camFocusY = 520.0f;
    float targetCamFocusX = 640.0f, targetCamFocusY = 520.0f;
    float camZoom = 1.0f, targetCamZoom = 1.0f;
    float iconBeatScale = 1.0f;
    int lastBeat = -1;

    int score = 0, combo = 0, misses = 0, maxCombo = 0;
    int sickCount = 0, goodCount = 0, badCount = 0, shitCount = 0;
    ResultsScreenAssets resultsUI;
    VideoCutscenePlayer videoPlayer;
    float holdScoreAccum = 0.0f;
    float health = 1.0f;
    std::vector<RatingPopup> popups;

    float laneConfirmTimer[4] = {0, 0, 0, 0};
    float oppConfirmTimer[4]  = {0, 0, 0, 0};
    bool old_pressed[4] = {false, false, false, false};
    bool gameOverConfirmed = false;
    bool gameOverRetrying = false;
    float gameOverTimer = 0.0f;
    float gameOverRetryTimer = 0.0f;
    bool opponentIsGf = false;
    bool isPaused = false;
    int pauseSelection = 0;
    bool practiceMode = false;
    int blueBallsCount = 0;
    bool prevTouchDown = false;

    auto setCameraTargetToChar = [&](int targetChar) {
        if (targetChar == 0) {
            // Focus su Player (BF)
            targetCamFocusX = curStage.def.bfX + curStage.def.bfCamX + charBF.def.camOffX;
            targetCamFocusY = (curStage.def.bfY - charBF.baseFrameH * 0.5f) + curStage.def.bfCamY + charBF.def.camOffY;
        } else if (targetChar == 1) {
            // Focus su Opponent (Dad)
            targetCamFocusX = curStage.def.dadX + curStage.def.dadCamX + charDad.def.camOffX;
            targetCamFocusY = (curStage.def.dadY - charDad.baseFrameH * 0.5f) + curStage.def.dadCamY + charDad.def.camOffY;
        } else {
            // Focus su GF
            targetCamFocusX = curStage.def.gfX;
            targetCamFocusY = curStage.def.gfY - charGF.baseFrameH * 0.5f;
        }
    };

    std::map<std::string, SparrowAtlas*> storyPropCache;
    auto prepareSong = [&](const SongEntry &entry, const std::string &diffKey) {
        mixer.stopAll();
        vita2d_wait_rendering_done();

        loadVSliceChart(entry, diffKey, chart);

        bool hasDynStage = curStage.load(entry.stage);
        std::string stDir = hasDynStage ? curStage.def.directory : "week1";
        isPixelStage = (entry.stage.find("school") != std::string::npos || stDir == "week6");

        opponentIsGf = (entry.opponent == "gf" || entry.opponent == entry.girlfriend);
        charBF.load(entry.player, stDir, "app0:/assets/images/BOYFRIEND");
        if (!opponentIsGf) charDad.load(entry.opponent, stDir, "app0:/assets/images/DADDY_DEAREST");
        else charDad.unload();
        charGF.load(entry.girlfriend, stDir, "app0:/assets/images/GF_assets");
        if (!isPixelStage) {
            if (charBF.atlas.tex)  vita2d_texture_set_filters(charBF.atlas.tex,  SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            if (charDad.atlas.tex) vita2d_texture_set_filters(charDad.atlas.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            if (charGF.atlas.tex)  vita2d_texture_set_filters(charGF.atlas.tex,  SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
        }
        isSserafimStage = (entry.stage == "sserafim");
        sserafimDarkAmt = sserafimDarkTarget = 0.0f;
        sserafimFlashAlpha = 0.0f;
        sserafimCoverVis = false;
        sserafimTruckLightAlpha = sserafimBackLightAlpha = 0.0f;
        sserafimPulseEnabled = false;
        sserafimDoorRevealTimer = -1.0f;
        sserafimYunjinCanDance = false;
        if (isSserafimStage) {
            sserafimVis[0] = true; sserafimVis[1] = false; sserafimVis[2] = false;
            sserafimVis[3] = false; sserafimVis[4] = false; sserafimVis[5] = false;
            for (int si = 0; si < 6; si++) sserafimSing[si] = false;
            charYunjin.load("sserafim-yunjin", stDir, "");
            charChaewon.load("sserafim-chaewon", stDir, "");
            charEunchae.load("sserafim-eunchae", stDir, "");
            if (charYunjin.atlas.tex)  vita2d_texture_set_filters(charYunjin.atlas.tex,  SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            if (charChaewon.atlas.tex) vita2d_texture_set_filters(charChaewon.atlas.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            if (charEunchae.atlas.tex) vita2d_texture_set_filters(charEunchae.atlas.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
            if (charYunjin.def.anims.count("doorclosed")) charYunjin.playAnim("doorclosed", 99999.0f, true, true);
            if (!hasDoorKickSfx) {
                std::string k1 = getAssetRoot() + "/sserafim/sounds/doorKick1.ogg";
                std::string k2 = getAssetRoot() + "/sserafim/sounds/doorKick2.ogg";
                if (fileExists(k1)) sfx_doorKick1.loadOgg(k1.c_str());
                if (fileExists(k2)) sfx_doorKick2.loadOgg(k2.c_str());
                hasDoorKickSfx = true;
            }
            if (atlas_sserafimLip.anims.empty()) {
                std::string lb = getAssetRoot() + "/sserafim/images/sserafim-lipsync";
                if (fileExists(lb + ".xml")) atlas_sserafimLip.load((lb + ".png").c_str(), (lb + ".xml").c_str());
                std::string ly = getAssetRoot() + "/sserafim/images/sserafim-lipsync-yunjin";
                if (fileExists(ly + ".xml")) atlas_sserafimLipYunjin.load((ly + ".png").c_str(), (ly + ".xml").c_str());
            }
        } else {
            charYunjin.unload();
            charChaewon.unload();
            charEunchae.unload();
        }
        popups.clear();

        SDL_LockAudio();
        bool isErectAudio = (diffKey == "erect" || diffKey == "nightmare");
        std::string instPath = (isErectAudio && fileExists(entry.audioDir + "/Inst-erect.ogg"))
            ? (entry.audioDir + "/Inst-erect.ogg") : (entry.audioDir + "/Inst.ogg");
        mixer.inst.open(instPath.c_str(), false);
        std::string pVoice = isErectAudio ? resolveVoicePath(entry.audioDir, entry.playerVocal + "-erect", "bf-erect") : "";
        if (pVoice.empty()) pVoice = resolveVoicePath(entry.audioDir, entry.playerVocal, "bf");
        std::string oVoice = isErectAudio ? resolveVoicePath(entry.audioDir, entry.opponentVocal + "-erect", "dad-erect") : "";
        if (oVoice.empty()) oVoice = resolveVoicePath(entry.audioDir, entry.opponentVocal, "dad");
        if (!pVoice.empty()) mixer.voices_bf.open(pVoice.c_str(), false);
        // Se la canzone ha una sola traccia vocale comune, non aprirla due volte!
        if (!oVoice.empty() && oVoice != pVoice) mixer.voices_dad.open(oVoice.c_str(), false);
        mixer.song_frames_played = 0;
        mixer.song_playing = false;
        SDL_UnlockAudio();

        float beatMs = 60000.0f / chart.bpm;
        countdownTimer = -4.0f * beatMs;
        countdownStep = 0;
        songStarted = false;
        isPaused = false;
        pauseSelection = 0;
        stageAnimTimer = 0.0f;
        phillyTrainMoving = false;
        phillyTrainX = 2000.0f;
        phillyTrainCooldown = 0;
        phillyLightColorIdx = 0;
        phillyLightAlpha = 1.0f;

        targetCamZoom = (curStage.def.cameraZoom > 0.1f) ? curStage.def.cameraZoom : 1.0f;
        camZoom = targetCamZoom * 1.05f;
        setCameraTargetToChar(1);
        camFocusX = (curStage.def.dadX + curStage.def.bfX) * 0.5f;
        camFocusY = targetCamFocusY;
        lastBeat = -1;

        score = 0; combo = 0; misses = 0; sickCount = 0; goodCount = 0; badCount = 0; shitCount = 0; maxCombo = 0;
        if (!storyPropCache.empty()) {
            vita2d_wait_rendering_done();
            for (auto &kv : storyPropCache) {
                if (kv.second) { kv.second->free(); delete kv.second; }
            }
            storyPropCache.clear();
        }
        health = 1.0f;
        for (int i = 0; i < 4; i++) {
            laneConfirmTimer[i] = 0.0f;
            oppConfirmTimer[i] = 0.0f;
            old_pressed[i] = false;
        }

        if (entry.id == "spookeez") {
            static SoundEffect sfx_spookyThunder;
            std::string thPath = getAssetRoot() + "/week2/sounds/thunder_1.ogg";
            if (fileExists(thPath) && sfx_spookyThunder.pcm.empty()) sfx_spookyThunder.loadOgg(thPath.c_str());
            if (!sfx_spookyThunder.pcm.empty()) mixer.playSfx(sfx_spookyThunder);
            flashAlpha = 235.0f;
            charBF.playAnim("scared", 1600.0f, true, true);
            charGF.playAnim("scared", 1600.0f, true, true);
        }
        if (entry.id == "roses") {
            if (auto *bfProp = curStage.findPropByAsset("bgFreaks")) {
                bfProp->def.idlePrefix = "BG fangirls dissuaded";
            }
        }
        if (entry.id == "thorns") {
            std::string scBase = getAssetRoot() + "/week6/images/weeb/senpaiCrazy";
            SparrowAtlas crazyAt;
            if (fileExists(scBase + ".png") && fileExists(scBase + ".xml") &&
                crazyAt.load((scBase + ".png").c_str(), (scBase + ".xml").c_str()) && !crazyAt.anims.empty()) {
                std::string sdAudio = getAssetRoot() + "/week6/sounds/Senpai_Dies.ogg";
                if (fileExists(sdAudio)) mixer.playBgm(sdAudio.c_str(), false);
                std::string cPref = crazyAt.anims.begin()->first;
                int totalF = (int)crazyAt.anims[cPref].size();
                SceCtrlData cpad{};
                float elapsed = 0.0f;
                uint64_t tPrev = sceKernelGetProcessTimeWide();
                float durMs = std::max(2600.0f, (totalF / 16.0f) * 1000.0f + 700.0f);
                while (elapsed < durMs) {
                    uint64_t tNow = sceKernelGetProcessTimeWide();
                    float dtC = std::min(50.0f, (float)(tNow - tPrev) / 1000.0f);
                    tPrev = tNow;
                    elapsed += dtC;
                    sceCtrlPeekBufferPositive(0, &cpad, 1);
                    if (elapsed > 500.0f && (cpad.buttons & (SCE_CTRL_START | SCE_CTRL_CROSS))) break;
                    int fi = std::min(totalF - 1, (int)((elapsed / 1000.0f) * 16.0f));
                    const SubTexture *st = crazyAt.getFrame(cPref, fi, false);
                    vita2d_start_drawing();
                    vita2d_clear_screen();
                    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(255, 27, 49, 255));
                    if (st) {
                        float fw = (float)(st->frameW > 0 ? st->frameW : st->w);
                        float fh = (float)(st->frameH > 0 ? st->frameH : st->h);
                        float sc = std::min(480.0f / std::max(1.0f, fh), 860.0f / std::max(1.0f, fw));
                        float shake = (elapsed > durMs * 0.45f) ? (((int)(elapsed / 35.0f) % 2) ? 6.0f : -6.0f) : 0.0f;
                        crazyAt.drawFrame(cPref, fi, 480.0f - (fw * sc) * 0.5f + shake, 272.0f - (fh * sc) * 0.5f, sc, sc, false, false);
                    }
                    if (elapsed > durMs - 550.0f) {
                        uint8_t wa = (uint8_t)std::min(255.0f, ((elapsed - (durMs - 550.0f)) / 550.0f) * 255.0f);
                        vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(255, 255, 255, wa));
                    }
                    vita2d_end_drawing();
                    vita2d_swap_buffers();
                    sceDisplayWaitVblankStart();
                }
                SDL_LockAudio();
                mixer.bgm_playing = false;
                mixer.bgm.close();
                SDL_UnlockAudio();
                vita2d_wait_rendering_done();
                crazyAt.free();
            }
        }
        bool playedWinterIntro = false;
        if (entry.id == "winter-horrorland") {
            playedWinterIntro = true;
            SDL_LockAudio();
            mixer.bgm_playing = false;
            mixer.song_playing = false;
            mixer.bgm.close();
            SDL_UnlockAudio();

            std::string lightsPath = getAssetRoot() + "/week5/sounds/Lights_Turn_On.ogg";
            bool lightsStarted = false;
            SceCtrlData cpad{};
            float elapsed = 0.0f;
            const float blackDurMs = 150.0f;
            const float holdTreeEndMs = 2150.0f;
            const float totalDurMs = 4650.0f;
            const float startCamX = 400.0f;
            const float startCamY = -2050.0f;
            const float startZoom = 2.5f;
            const float endCamX = camFocusX;
            const float endCamY = camFocusY;
            const float endZoom = targetCamZoom;
            uint64_t tPrev = sceKernelGetProcessTimeWide();

            while (elapsed < totalDurMs) {
                uint64_t tNow = sceKernelGetProcessTimeWide();
                float dtC = std::min(50.0f, (float)(tNow - tPrev) / 1000.0f);
                tPrev = tNow;
                elapsed += dtC;
                stageAnimTimer += dtC;
                charGF.update(dtC);
                charDad.update(dtC);
                charBF.update(dtC);

                sceCtrlPeekBufferPositive(0, &cpad, 1);
                if (elapsed > 600.0f && (cpad.buttons & (SCE_CTRL_START | SCE_CTRL_CROSS))) break;

                if (!lightsStarted && elapsed >= blackDurMs) {
                    lightsStarted = true;
                    if (fileExists(lightsPath)) mixer.playBgm(lightsPath.c_str(), false);
                }

                float curCamX = startCamX;
                float curCamY = startCamY;
                float curZoom = startZoom;
                if (elapsed > holdTreeEndMs) {
                    float t = std::min(1.0f, (elapsed - holdTreeEndMs) / (totalDurMs - holdTreeEndMs));
                    // QuadInOut ease fedele a winter-horrorland.hxc
                    float ease = (t < 0.5f) ? (2.0f * t * t) : (1.0f - 2.0f * (1.0f - t) * (1.0f - t));
                    curCamX = startCamX + (endCamX - startCamX) * ease;
                    curCamY = startCamY + (endCamY - startCamY) * ease;
                    curZoom = startZoom + (endZoom - startZoom) * ease;
                }

                vita2d_wait_rendering_done();
                vita2d_start_drawing();
                vita2d_clear_screen();
                if (elapsed < blackDurMs) {
                    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 255));
                } else {
                    curStage.drawLayerRange(-10000, curStage.def.gfZ, curCamX, curCamY, curZoom, stageAnimTimer);
                    charGF.drawVSlice(curStage.def.gfX, curStage.def.gfY, curCamX, curCamY, curZoom, false);
                    curStage.drawLayerRange(curStage.def.gfZ, curStage.def.dadZ, curCamX, curCamY, curZoom, stageAnimTimer);
                    charDad.drawVSlice(curStage.def.dadX, curStage.def.dadY, curCamX, curCamY, curZoom, false);
                    curStage.drawLayerRange(curStage.def.dadZ, curStage.def.bfZ, curCamX, curCamY, curZoom, stageAnimTimer);
                    charBF.drawVSlice(curStage.def.bfX, curStage.def.bfY, curCamX, curCamY, curZoom, true);
                    curStage.drawLayerRange(curStage.def.bfZ, 10000, curCamX, curCamY, curZoom, stageAnimTimer);
                }
                vita2d_end_drawing();
                vita2d_swap_buffers();
                sceDisplayWaitVblankStart();
            }

            SDL_LockAudio();
            mixer.bgm_playing = false;
            mixer.bgm.close();
            SDL_UnlockAudio();
            camFocusX = endCamX;
            camFocusY = endCamY;
            camZoom = endZoom;
        }
        activeDialogue = loadSongDialogue(entry.id);
        if (!activeDialogue.empty()) {
            dialogueIdx = 0;
            dialogueCharTimer = 0.0f;
            dialogueVisibleChars = 0;
            fadeAlpha = 255.0f;
            state = GameState::DIALOGUE;
        } else {
            fadeAlpha = playedWinterIntro ? 0.0f : 255.0f;
            std::string cutName = "";
        if (entry.id == "ugh") cutName = "ughCutscene";
        else if (entry.id == "guns") cutName = "gunsCutscene";
        else if (entry.id == "stress") cutName = "stressCutscene";
        else if (entry.id == "darnell") cutName = "darnellCutscene";
        else if (entry.id == "blazin") cutName = "2hotCutscene";
        else if (entry.id == "spaghetti") cutName = "spaghettiCutscene";
        std::string vvidPath = cutName.empty() ? "" : (getAssetRoot() + "/videos/" + cutName + ".vvid");
        std::string voggPath = cutName.empty() ? "" : (getAssetRoot() + "/videos/" + cutName + ".ogg");
        if (!vvidPath.empty() && fileExists(vvidPath) && videoPlayer.open(vvidPath, GameState::GAMEPLAY)) {
            SDL_LockAudio();
            mixer.bgm_playing = false;
            mixer.song_playing = false;
            SDL_UnlockAudio();
            if (fileExists(voggPath)) mixer.playBgm(voggPath.c_str(), false);
            state = GameState::VIDEO_CUTSCENE;
        } else {
            state = GameState::GAMEPLAY;
        }
        }
    };

    const char *bfSingStates[4]  = {"singLEFT", "singDOWN", "singUP", "singRIGHT"};
    const char *bfMissStates[4]  = {"singLEFTmiss", "singDOWNmiss", "singUPmiss", "singRIGHTmiss"};
    const char *staticArrows[4]  = {"arrow static instance 1", "arrow static instance 2", "arrow static instance 4", "arrow static instance 3"};
    const char *pressArrows[4]   = {"left press instance 1", "down press instance 1", "up press instance 1", "right press instance 1"};
    const char *confirmArrows[4] = {"left confirm instance 1", "down confirm instance 1", "up confirm instance 1", "right confirm instance 1"};
    const char *coloredNotes[4]  = {"purple instance 1", "blue instance 1", "green instance 1", "red instance 1"};
    const char *holdPieces[4]    = {"purple hold piece instance 1", "blue hold piece instance 1", "green hold piece instance 1", "red hold piece instance 1"};
    const char *holdEnds[4]      = {"pruple end hold instance 1", "blue hold end instance 1", "green hold end instance 1", "red hold end instance 1"};

    uint64_t last_tick = sceKernelGetProcessTimeWide();

    auto triggerBack = [&](GameState dest) {
        if (!backPending) {
            backPending = true;
            backAnimTimer = 0.0f;
            menuConfirmTimer = 0.0f;
            backTargetState = dest;
            mixer.playSfx(sfx_cancel);
        }
    };
    auto drawAbotUnderNene = [&]() {
        if (charGF.def.id.find("nene") != 0) return;
        float sc = camZoom * VITA_VIEW_SCALE;
        float spW = tex_abotSpeaker ? (float)vita2d_texture_get_width(tex_abotSpeaker) : 920.0f;
        float spH = tex_abotSpeaker ? (float)vita2d_texture_get_height(tex_abotSpeaker) : 340.0f;
        float sx, sy;
        // Centra la cassa A-Bot orizzontalmente sotto Nene e la appoggia a terra sotto i suoi piedi
        worldToVitaScreen(curStage.def.gfX - spW * 0.5f + 15.0f, curStage.def.gfY - spH * 0.42f - 18.0f, camFocusX, camFocusY, 1.0f, 1.0f, camZoom, sx, sy);
        float vizCenterX = sx + spW * 0.50f * sc;
        float vizTopY    = sy + spH * 0.16f * sc;
        if (tex_abotStereoBG) {
            float bgW = (float)vita2d_texture_get_width(tex_abotStereoBG);
            vita2d_draw_texture_scale(tex_abotStereoBG, vizCenterX - bgW * 0.5f * sc, vizTopY, sc, sc);
        }
        if (!atlas_abotViz.anims.empty()) {
            float beatMs = std::max(100.0f, 60000.0f / chart.bpm);
            float beatPhase = std::fmod(std::max(0.0f, stageAnimTimer), beatMs) / beatMs;
            float vizStartX = vizCenterX - 185.0f * sc;
            for (int b = 1; b <= 7; b++) {
                char pref[32];
                snprintf(pref, sizeof(pref), "viz%d", b);
                std::string p = atlas_abotViz.findBestPrefix(pref);
                if (!p.empty()) {
                    float wave = 0.5f + 0.5f * std::sin(stageAnimTimer * 0.014f + b * 1.15f);
                    int f = std::min(5, std::max(0, (int)((1.0f - beatPhase) * 3.5f + wave * 2.5f)));
                    atlas_abotViz.drawFrame(p, f, vizStartX + (b - 1) * 58.0f * sc, vizTopY + 34.0f * sc, sc, sc, false, false);
                }
            }
        }
        if (tex_abotSpeaker) {
            vita2d_draw_texture_scale(tex_abotSpeaker, sx, sy, sc, sc);
        }
    };

    auto drawBackButton = [&]() {
        if (atlas_backBtn.anims.empty()) return;
        std::string pref = atlas_backBtn.findBestPrefix("back");
        if (pref.empty()) pref = atlas_backBtn.anims.begin()->first;
        int f = backPending ? std::min(14, 5 + (int)((backAnimTimer / 1000.0f) * 24.0f)) : 0;
        atlas_backBtn.drawFrame(pref, f, 844.0f, 434.0f, 0.36f, 0.36f, false, false);
    };

    while (true) {
        uint64_t now = sceKernelGetProcessTimeWide();
        float dtMs = std::min(50.0f, (float)(now - last_tick) / 1000.0f);
        if (dtMs > 0.1f) fpsSmooth += ((1000.0f / dtMs) - fpsSmooth) * 0.1f;
        last_tick = now;

        old_pad = pad;
        sceCtrlPeekBufferPositive(0, &pad, 1);
        sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1);
        sceTouchPeek(SCE_TOUCH_PORT_BACK, &backTouch, 1);
        uint32_t justBtn = pad.buttons & ~old_pad.buttons;
        bool justTouched = (touch.reportNum > 0 && old_pad.buttons == 0 && uiTimer > 350.0f);

        if (flashAlpha > 0.0f) flashAlpha = std::max(0.0f, flashAlpha - dtMs * 0.35f);
        if (fadeAlpha > 0.0f)  fadeAlpha  = std::max(0.0f, fadeAlpha - dtMs * 0.65f);

        // ==========================================
        // 1. TITLE SCREEN
        // ==========================================
                if (storyArrowLTimer > 0.0f) storyArrowLTimer = std::max(0.0f, storyArrowLTimer - dtMs);
        if (storyArrowRTimer > 0.0f) storyArrowRTimer = std::max(0.0f, storyArrowRTimer - dtMs);
        if (fpArrowLTimer > 0.0f) fpArrowLTimer = std::max(0.0f, fpArrowLTimer - dtMs);
        if (fpArrowRTimer > 0.0f) fpArrowRTimer = std::max(0.0f, fpArrowRTimer - dtMs);
        if (backPending) {
            backAnimTimer += dtMs;
            if (backAnimTimer >= 320.0f) {
                backPending = false;
                backAnimTimer = 0.0f;
                menuConfirmTimer = 0.0f;
                uiTimer = 0.0f;
                djState = "Intro";
                djStateTimer = 0.0f;
                djAfkTimer = 0.0f;
                wasInFreeplay = false;
                if (fpPlayingPreview) {
                    mixer.playBgm(getMenuMusicPath().c_str(), true);
                    fpPlayingPreview = false;
                }
                state = backTargetState;
                continue;
            }
        }
        if (state == GameState::TITLE_SCREEN) {
            uiTimer += dtMs;
            logoAnimTimer += dtMs;
            gfTitleTimer += dtMs;

            float menuBeatMs = 60000.0f / 102.0f;
            int curMenuBeat = (int)(uiTimer / menuBeatMs);
            if (curMenuBeat > titleBeat) {
                titleBeat = curMenuBeat;
                logoAnimTimer = 0.0f;
                gfTitleDir = 1 - gfTitleDir;
                gfTitleTimer = (gfTitleDir == 0) ? 0.0f : (15.0f / 24.0f) * 1000.0f;
                if (titleBeat == 16 && !titleSkipped) {
                    titleSkipped = true;
                    flashAlpha = 255.0f;
                }
            }

            if ((justBtn & (SCE_CTRL_CROSS | SCE_CTRL_START)) || justTouched) {
                if (!titleSkipped) {
                    titleSkipped = true;
                    flashAlpha = 255.0f;
                    mixer.playSfx(sfx_scroll);
                } else {
                    flashAlpha = 255.0f;
                    fadeAlpha = 200.0f;
                    mixer.playSfx(sfx_confirm);
                    menuConfirmTimer = 0.0f;
                    uiTimer = 0.0f;
                    state = GameState::MAIN_MENU;
                    continue;
                }
            }

            vita2d_start_drawing();
            vita2d_clear_screen();

            if (!titleSkipped) {
                if (titleBeat < 9) {
                    if (titleBeat >= 1) alphabet.drawCentered("NINJAMUFFIN99", 480.0f, 110.0f, 0.72f, uiTimer);
                    if (titleBeat >= 2) alphabet.drawCentered("PHANTOMARCADE", 480.0f, 170.0f, 0.72f, uiTimer);
                    if (titleBeat >= 3) alphabet.drawCentered("KAWAISPRITE - EVILSK8R", 480.0f, 230.0f, 0.65f, uiTimer);
                    if (titleBeat >= 5) alphabet.drawCentered("PRESENT", 480.0f, 310.0f, 0.75f, uiTimer);
                } else {
                    if (titleBeat >= 9)  alphabet.drawCentered("FRIDAY", 480.0f, 130.0f, 0.95f, uiTimer);
                    if (titleBeat >= 11) alphabet.drawCentered("NIGHT", 480.0f, 220.0f, 0.95f, uiTimer);
                    if (titleBeat >= 13) alphabet.drawCentered("FUNKIN!", 480.0f, 310.0f, 0.95f, uiTimer);
                }
            } else {
                atlas_gfTitle.drawFrame("gfDance", (int)((gfTitleTimer / 1000.0f) * 24.0f), 430.0f, 25.0f, 1.32f, 1.32f, false, true);
                atlas_logo.drawFrame("logo bumpin", (int)((logoAnimTimer / 1000.0f) * 24.0f), -25.0f, -25.0f, 0.66f, 0.66f, false, false);

                float blink = (std::sin(uiTimer * 0.008f) > 0.0f) ? 1.0f : 0.45f;
                alphabet.drawCentered("PRESS X TO BEGIN", 480.0f, 455.0f, 0.68f * (0.96f + 0.04f * blink), uiTimer);
            }

            if (flashAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(255, 255, 255, (uint8_t)flashAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 2. MAIN MENU
        // ==========================================
        if (state == GameState::MAIN_MENU) {
            uiTimer += dtMs;
            float smooth = std::min(1.0f, dtMs * 0.015f);
            menuBgLerpY += ((-10.0f - selectedMainMenu * 12.0f) - menuBgLerpY) * smooth;

            for (int i = 0; i < 4; i++) {
                float tScale = (i == selectedMainMenu) ? 0.64f : 0.53f;
                float tX     = (i == selectedMainMenu) ? 270.0f : 320.0f;
                menuItemScale[i] += (tScale - menuItemScale[i]) * smooth;
                menuItemX[i]     += (tX - menuItemX[i]) * smooth;
            }

            if (menuConfirmTimer > 0.0f) {
                menuConfirmTimer -= dtMs;
                if (menuConfirmTimer <= 0.0f) {
                    fadeAlpha = 255.0f;
                    if (selectedMainMenu == 0) {
                        uiTimer = 0.0f;
                        state = GameState::STORY_MENU;
                        continue;
                    } else if (selectedMainMenu == 1) {
                        uiTimer = 0.0f;
                        freeplayScrollY = (float)selectedSong;
                        state = GameState::FREEPLAY_MENU;
                        continue;
                    } else if (selectedMainMenu == 2) {
                        uiTimer = 0.0f;
                        state = GameState::OPTIONS_MENU;
                        continue;
                    } else if (selectedMainMenu == 3) {
                        uiTimer = 0.0f;
                        state = GameState::CREDITS_MENU;
                        continue;
                    }
                }
            } else {
                if (justBtn & SCE_CTRL_UP) {
                    selectedMainMenu = (selectedMainMenu + 3) % 4;
                    menuInfoMsg = "";
                    mixer.playSfx(sfx_scroll);
                }
                if (justBtn & SCE_CTRL_DOWN) {
                    selectedMainMenu = (selectedMainMenu + 1) % 4;
                    menuInfoMsg = "";
                    mixer.playSfx(sfx_scroll);
                }
                if ((justBtn & SCE_CTRL_CROSS) || justTouched) {
                    mixer.playSfx(sfx_confirm);
                    menuConfirmTimer = 550.0f;
                }
                if (justBtn & SCE_CTRL_CIRCLE) {
                    mixer.playSfx(sfx_cancel);
                    uiTimer = 0.0f;
                    state = GameState::TITLE_SCREEN;
                    continue;
                }
            }

            vita2d_start_drawing();
            vita2d_clear_screen();

            int menuFrame = (int)((uiTimer / 1000.0f) * 24.0f);
            if (tex_dokiScrollBG) {
                // Main Menu in stile DDTO++ (scrollingBG + personaggi club + Credits_LeftSide + DDLC logo)
                int bgW = std::max(1, (int)vita2d_texture_get_width(tex_dokiScrollBG));
                int bgH = std::max(1, (int)vita2d_texture_get_height(tex_dokiScrollBG));
                float ox = std::fmod(-(uiTimer * 0.04f), (float)bgW);
                float oy = std::fmod(-(uiTimer * 0.04f), (float)bgH);
                if (ox > 0.0f) ox -= (float)bgW;
                if (oy > 0.0f) oy -= (float)bgH;
                for (float y = oy; y < 544.0f; y += (float)bgH) {
                    for (float x = ox; x < 960.0f; x += (float)bgW) {
                        vita2d_draw_texture(tex_dokiScrollBG, x, y);
                    }
                }
                if (atlas_dokiMenuChar.tex && !atlas_dokiMenuChar.anims.empty()) {
                    std::string mp = atlas_dokiMenuChar.findBestPrefix("Doki together club");
                    if (mp.empty()) mp = atlas_dokiMenuChar.anims.begin()->first;
                    const SubTexture *mst = atlas_dokiMenuChar.getFrame(mp, 0, true);
                    float mfw = mst ? (float)(mst->frameW > 0 ? mst->frameW : mst->w) * atlas_dokiMenuChar.atlasScale : 500.0f;
                    float mfh = mst ? (float)(mst->frameH > 0 ? mst->frameH : mst->h) * atlas_dokiMenuChar.atlasScale : 500.0f;
                    float msc = std::min(510.0f / std::max(1.0f, mfh), 540.0f / std::max(1.0f, mfw));
                    atlas_dokiMenuChar.drawFrame(mp, (int)((uiTimer / 1000.0f) * 21.0f), 945.0f - mfw * msc, 544.0f - mfh * msc, msc, msc, false, true);
                }
                if (tex_dokiLeftSide) {
                    float lsh = (float)std::max(1, (int)vita2d_texture_get_height(tex_dokiLeftSide));
                    float lsc = 544.0f / lsh;
                    vita2d_draw_texture_scale(tex_dokiLeftSide, -40.0f, 0.0f, lsc, lsc);
                } else {
                    vita2d_draw_rectangle(0, 0, 390, 544, RGBA8(255, 195, 225, 235));
                }
                if (atlas_dokiLogo.tex && !atlas_dokiLogo.anims.empty()) {
                    std::string lp = atlas_dokiLogo.findBestPrefix("logo bumpin");
                    if (lp.empty()) lp = atlas_dokiLogo.anims.begin()->first;
                    const SubTexture *lst = atlas_dokiLogo.getFrame(lp, 0, true);
                    float lfw = lst ? (float)(lst->frameW > 0 ? lst->frameW : lst->w) * atlas_dokiLogo.atlasScale : 400.0f;
                    float lfh = lst ? (float)(lst->frameH > 0 ? lst->frameH : lst->h) * atlas_dokiLogo.atlasScale : 300.0f;
                    float lsc = std::min(210.0f / std::max(1.0f, lfh), 310.0f / std::max(1.0f, lfw));
                    atlas_dokiLogo.drawFrame(lp, menuFrame, 28.0f, 10.0f, lsc, lsc, false, true);
                }
                const char *dokiLabels[4] = {"Story Mode", "Freeplay", "Options", "Credits"};
                for (int i = 0; i < 4; i++) {
                    bool sel = (i == selectedMainMenu);
                    if (menuConfirmTimer > 0.0f && sel && (((int)(menuConfirmTimer / 50.0f) % 2) == 0)) continue;
                    float my = 278.0f + i * 58.0f;
                    float mx = sel ? 62.0f : 44.0f;
                    unsigned int col = sel ? RGBA8(255, 80, 165, 255) : RGBA8(255, 255, 255, 255);
                    vita2d_pgf_draw_text(font, (int)mx + 2, (int)my + 2, RGBA8(60, 15, 40, 230), sel ? 1.55f : 1.35f, dokiLabels[i]);
                    vita2d_pgf_draw_text(font, (int)mx, (int)my, col, sel ? 1.55f : 1.35f, dokiLabels[i]);
                }
            } else {
                bool useMagenta = (menuConfirmTimer > 0.0f) && (((int)(menuConfirmTimer / 60.0f) % 2) == 0);
                vita2d_texture *bg = (useMagenta && tex_menuMagenta) ? tex_menuMagenta : tex_menuBG;
                if (bg) vita2d_draw_texture_scale(bg, -32.0f, menuBgLerpY, 1.05f, 1.15f);

                for (int i = 0; i < 4; i++) {
                    bool sel = (i == selectedMainMenu);
                    if (menuConfirmTimer > 0.0f && sel && (((int)(menuConfirmTimer / 50.0f) % 2) == 0)) continue;
                    atlas_menu[i].drawFrame(sel ? menuSelNames[i] : menuIdleNames[i], menuFrame, menuItemX[i], 42.0f + i * 116.0f, menuItemScale[i], menuItemScale[i], false, true);
                }
            }

            if (!menuInfoMsg.empty()) {
                vita2d_draw_rectangle(0, 496, 960, 48, RGBA8(0, 0, 0, 215));
                vita2d_pgf_draw_text(font, 280, 527, RGBA8(0, 255, 220, 255), 1.0f, menuInfoMsg.c_str());
            }

            if (flashAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(255, 255, 255, (uint8_t)flashAlpha));
            if (fadeAlpha > 0.0f)  vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 2B. OPTIONS MENU
        // ==========================================
        if (state == GameState::OPTIONS_MENU) {
            uiTimer += dtMs;
            const int numOpts = 7;

            if (editingKeybinds) {
                if (waitingForBind) {
                    if (bindWaitRelease) {
                        if (pad.buttons == 0 && backTouch.reportNum == 0) {
                            bindWaitRelease = false;
                        }
                    } else {
                        if (justBtn & SCE_CTRL_START) {
                            waitingForBind = false;
                            mixer.playSfx(sfx_cancel);
                        } else {
                            static const uint32_t allowedBtns[] = {
                                SCE_CTRL_LEFT, SCE_CTRL_DOWN, SCE_CTRL_UP, SCE_CTRL_RIGHT,
                                SCE_CTRL_SQUARE, SCE_CTRL_CROSS, SCE_CTRL_TRIANGLE, SCE_CTRL_CIRCLE,
                                SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER
                            };
                            uint32_t captured = BIND_NONE;
                            for (uint32_t b : allowedBtns) {
                                if (justBtn & b) { captured = b; break; }
                            }
                            if (captured == BIND_NONE && backTouch.reportNum > 0 && oldBackTouchNum == 0) {
                                float bx = (float)backTouch.report[0].x * 960.0f / 1920.0f;
                                int z = std::max(0, std::min(3, (int)(bx / 240.0f)));
                                captured = 0x10000000u | (1u << z);
                            }
                            if (captured != BIND_NONE) {
                                if (kbCol == 0) optBindPrimary[kbRow] = captured;
                                else            optBindSecondary[kbRow] = captured;
                                waitingForBind = false;
                                mixer.playSfx(sfx_scroll);
                                saveOptions();
                            }
                        }
                    }
                } else {
                    if (justBtn & SCE_CTRL_UP)    { kbRow = (kbRow + 3) % 4; mixer.playSfx(sfx_scroll); }
                    if (justBtn & SCE_CTRL_DOWN)  { kbRow = (kbRow + 1) % 4; mixer.playSfx(sfx_scroll); }
                    if (justBtn & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) { kbCol = 1 - kbCol; mixer.playSfx(sfx_scroll); }
                    if (justBtn & SCE_CTRL_CROSS) {
                        waitingForBind = true;
                        bindWaitRelease = true;
                        mixer.playSfx(sfx_scroll);
                    }
                    if (justBtn & SCE_CTRL_TRIANGLE) {
                        if (kbCol == 0) optBindPrimary[kbRow] = BIND_NONE;
                        else            optBindSecondary[kbRow] = BIND_NONE;
                        mixer.playSfx(sfx_cancel);
                        saveOptions();
                    }
                    if (justBtn & SCE_CTRL_SELECT) {
                        optBindPrimary[0] = SCE_CTRL_LEFT;   optBindSecondary[0] = SCE_CTRL_SQUARE;
                        optBindPrimary[1] = SCE_CTRL_DOWN;   optBindSecondary[1] = SCE_CTRL_CROSS;
                        optBindPrimary[2] = SCE_CTRL_UP;     optBindSecondary[2] = SCE_CTRL_TRIANGLE;
                        optBindPrimary[3] = SCE_CTRL_RIGHT;  optBindSecondary[3] = SCE_CTRL_CIRCLE;
                        mixer.playSfx(sfx_scroll);
                        saveOptions();
                    }
                    if (justBtn & SCE_CTRL_CIRCLE) {
                        editingKeybinds = false;
                        saveOptions();
                        mixer.playSfx(sfx_cancel);
                    }
                }
                oldBackTouchNum = (int)backTouch.reportNum;

                vita2d_start_drawing();
                vita2d_clear_screen();
                if (tex_menuDesat) vita2d_draw_texture_tint_scale(tex_menuDesat, -32.0f, -20.0f, 1.05f, 1.15f, RGBA8(75, 85, 115, 255));
                else vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(28, 32, 46, 255));
                vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(10, 12, 20, 155));

                vita2d_draw_rectangle(0, 0, 960, 74, RGBA8(0, 0, 0, 175));
                vita2d_pgf_draw_text(font, 56, 50, RGBA8(255, 255, 255, 255), 1.55f, "CONTROLS / KEYBINDS");
                vita2d_pgf_draw_text(font, 520, 46, RGBA8(190, 200, 220, 220), 0.85f, "X: Bind   TRIANGLE: Clear   SELECT: Reset   O: Back");

                vita2d_draw_rectangle(70, 96, 820, 368, RGBA8(16, 18, 28, 210));
                vita2d_draw_rectangle(70, 96, 820, 3, RGBA8(0, 240, 215, 180));

                vita2d_pgf_draw_text(font, 110, 134, RGBA8(170, 185, 215, 230), 0.95f, "NOTE LANE");
                vita2d_pgf_draw_text(font, 390, 134, RGBA8(170, 185, 215, 230), 0.95f, "PRIMARY");
                vita2d_pgf_draw_text(font, 650, 134, RGBA8(170, 185, 215, 230), 0.95f, "SECONDARY");

                const char *laneNames[4] = { "LEFT", "DOWN", "UP", "RIGHT" };
                const unsigned int laneCols[4] = {
                    (unsigned int)RGBA8(194, 75, 153, 255), (unsigned int)RGBA8(0, 255, 255, 255),
                    (unsigned int)RGBA8(18, 250, 5, 255),   (unsigned int)RGBA8(249, 57, 63, 255)
                };
                for (int r = 0; r < 4; r++) {
                    float ry = 154.0f + r * 72.0f;
                    vita2d_draw_rectangle(88, ry, 784, 56, RGBA8(255, 255, 255, 14));
                    vita2d_draw_rectangle(88, ry, 8, 56, laneCols[r]);
                    vita2d_pgf_draw_text(font, 115, (int)(ry + 36.0f), RGBA8(255, 255, 255, 255), 1.25f, laneNames[r]);

                    for (int c = 0; c < 2; c++) {
                        float bx = (c == 0) ? 350.0f : 610.0f;
                        bool sel = (r == kbRow && c == kbCol);
                        unsigned int boxCol = sel
                            ? (waitingForBind ? RGBA8(255, 175, 40, 230) : RGBA8(0, 195, 180, 210))
                            : RGBA8(35, 40, 58, 220);
                        vita2d_draw_rectangle(bx, ry + 6.0f, 220.0f, 44.0f, boxCol);
                        const char *lbl = (sel && waitingForBind)
                            ? "PRESS BUTTON..."
                            : bindToName(c == 0 ? optBindPrimary[r] : optBindSecondary[r]);
                        vita2d_pgf_draw_text(font, (int)(bx + 18.0f), (int)(ry + 35.0f),
                                             RGBA8(255, 255, 255, 255), 1.05f, lbl);
                    }
                }

                vita2d_draw_rectangle(0, 482, 960, 62, RGBA8(0, 0, 0, 215));
                const char *hint = waitingForBind
                    ? "Press any physical PS Vita button (D-Pad, Face, L/R) or tap Rear Touchpad (4 zones). START: Cancel."
                    : "Tip: Touch the back of the Vita while binding to assign Rear Touch Zones 1-4 directly to any lane.";
                vita2d_pgf_draw_text(font, 48, 520, waitingForBind ? RGBA8(255, 215, 80, 255) : RGBA8(220, 225, 240, 240), 0.90f, hint);

                if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
                vita2d_end_drawing();
                vita2d_swap_buffers();
                sceDisplayWaitVblankStart();
                continue;
            }

            bool changed = false;
            if (justBtn & SCE_CTRL_UP) {
                selectedOption = (selectedOption + numOpts - 1) % numOpts;
                mixer.playSfx(sfx_scroll);
            }
            if (justBtn & SCE_CTRL_DOWN) {
                selectedOption = (selectedOption + 1) % numOpts;
                mixer.playSfx(sfx_scroll);
            }
            if (selectedOption == 6 && (justBtn & (SCE_CTRL_CROSS | SCE_CTRL_RIGHT))) {
                editingKeybinds = true;
                waitingForBind = false;
                oldBackTouchNum = (int)backTouch.reportNum;
                mixer.playSfx(sfx_scroll);
                continue;
            }

            int dir = 0;
            if (justBtn & SCE_CTRL_LEFT)  dir = -1;
            if (justBtn & SCE_CTRL_RIGHT) dir = +1;
            if ((justBtn & SCE_CTRL_CROSS) && (selectedOption == 1 || selectedOption == 2 || selectedOption == 3 || selectedOption == 5)) dir = +1;

            if (dir != 0) {
                if (selectedOption == 0) {
                    optVolume = std::max(0.0f, std::min(1.0f, optVolume + dir * 0.05f));
                    mixer.masterVolume = optVolume;
                    changed = true;
                } else if (selectedOption == 1) {
                    optDownscroll = !optDownscroll;
                    changed = true;
                } else if (selectedOption == 2) {
                    optRearTouch = !optRearTouch;
                    changed = true;
                } else if (selectedOption == 3) {
                    optGhostTapping = !optGhostTapping;
                    changed = true;
                } else if (selectedOption == 4) {
                    optAudioOffset = std::max(-200, std::min(200, optAudioOffset + dir * 5));
                    changed = true;
                } else if (selectedOption == 5) {
                    optShowFps = !optShowFps;
                    changed = true;
                }
                if (changed) {
                    mixer.playSfx(sfx_scroll);
                    saveOptions();
                }
            }
            if (justBtn & SCE_CTRL_CIRCLE) {
                saveOptions();
                mixer.playSfx(sfx_cancel);
                fadeAlpha = 180.0f;
                uiTimer = 0.0f;
                state = GameState::MAIN_MENU;
                continue;
            }

            vita2d_start_drawing();
            vita2d_clear_screen();

            if (tex_menuDesat) vita2d_draw_texture_tint_scale(tex_menuDesat, -32.0f, -20.0f, 1.05f, 1.15f, RGBA8(75, 85, 115, 255));
            else vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(28, 32, 46, 255));
            vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(10, 12, 20, 145));

            // Header
            vita2d_draw_rectangle(0, 0, 960, 74, RGBA8(0, 0, 0, 175));
            vita2d_pgf_draw_text(font, 56, 50, RGBA8(255, 255, 255, 255), 1.65f, "OPTIONS");
            vita2d_pgf_draw_text(font, 620, 46, RGBA8(190, 200, 220, 220), 0.90f, "LEFT/RIGHT: Change   O: Back");

            // Panel
            vita2d_draw_rectangle(70, 92, 820, 378, RGBA8(16, 18, 28, 205));
            vita2d_draw_rectangle(70, 92, 820, 3, RGBA8(120, 140, 180, 160));

            const char *optLabels[7] = {
                "Master Volume",
                "Scroll Direction",
                "Rear Touchpad (Play)",
                "Ghost Tapping",
                "Audio Offset",
                "Show FPS Counter",
                "Controls / Keybinds"
            };
            const char *optDescs[7] = {
                "Adjust overall music and sound effects volume.",
                "Choose whether notes fall down (Downscroll) or rise up (Upscroll).",
                "Enable the PS Vita rear touchpad as 4 extra note lanes during gameplay.",
                "Allow pressing note lanes with no note nearby without getting a miss.",
                "Fine-tune note timing in milliseconds (useful for Bluetooth audio).",
                "Display a real-time FPS counter in the top-left corner during gameplay.",
                "Remap the 4 note lanes to any PS Vita physical button or rear touchpad zone."
            };
            char valBuf[64];
            for (int i = 0; i < numOpts; i++) {
                float ry = 104.0f + i * 50.0f;
                bool sel = (i == selectedOption);
                if (sel) {
                    vita2d_draw_rectangle(84, ry, 792, 42, RGBA8(255, 255, 255, 32));
                    vita2d_draw_rectangle(84, ry, 6, 42, RGBA8(0, 240, 215, 255));
                }
                if (i == 0)      snprintf(valBuf, sizeof(valBuf), "< %d%% >", (int)(optVolume * 100.0f + 0.5f));
                else if (i == 1) snprintf(valBuf, sizeof(valBuf), "< %s >", optDownscroll ? "DOWNSCROLL" : "UPSCROLL");
                else if (i == 2) snprintf(valBuf, sizeof(valBuf), "< %s >", optRearTouch ? "ON" : "OFF");
                else if (i == 3) snprintf(valBuf, sizeof(valBuf), "< %s >", optGhostTapping ? "ON" : "OFF");
                else if (i == 4) snprintf(valBuf, sizeof(valBuf), "< %+d ms >", optAudioOffset);
                else if (i == 5) snprintf(valBuf, sizeof(valBuf), "< %s >", optShowFps ? "ON" : "OFF");
                else             snprintf(valBuf, sizeof(valBuf), "[ CONFIGURE (X) ]");

                vita2d_pgf_draw_text(font, 110, (int)(ry + 28.0f),
                                     sel ? RGBA8(255, 255, 255, 255) : RGBA8(195, 200, 215, 225),
                                     1.10f, optLabels[i]);
                vita2d_pgf_draw_text(font, 610, (int)(ry + 28.0f),
                                     sel ? RGBA8(0, 245, 215, 255) : RGBA8(170, 180, 200, 210),
                                     1.08f, valBuf);
            }

            // Description bar
            vita2d_draw_rectangle(0, 482, 960, 62, RGBA8(0, 0, 0, 205));
            vita2d_pgf_draw_text(font, 70, 520, RGBA8(220, 225, 240, 240), 0.95f, optDescs[selectedOption]);

            if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 2C. CREDITS MENU
        // ==========================================
        if (state == GameState::CREDITS_MENU) {
            uiTimer += dtMs;
            if ((justBtn & SCE_CTRL_CIRCLE) || (justBtn & SCE_CTRL_CROSS)) {
                mixer.playSfx(sfx_cancel);
                fadeAlpha = 180.0f;
                uiTimer = 0.0f;
                state = GameState::MAIN_MENU;
                continue;
            }

            vita2d_start_drawing();
            vita2d_clear_screen();

            if (tex_menuDesat) vita2d_draw_texture_tint_scale(tex_menuDesat, -32.0f, -20.0f, 1.05f, 1.15f, RGBA8(85, 82, 108, 255));
            else vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(30, 30, 42, 255));
            vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(10, 10, 18, 150));

            // Header
            vita2d_draw_rectangle(0, 0, 960, 74, RGBA8(0, 0, 0, 175));
            vita2d_pgf_draw_text(font, 56, 50, RGBA8(255, 255, 255, 255), 1.65f, "CREDITS");
            vita2d_pgf_draw_text(font, 740, 46, RGBA8(190, 200, 220, 220), 0.90f, "Press O to go back");

            // Main neutral card
            vita2d_draw_rectangle(80, 96, 800, 376, RGBA8(16, 18, 28, 210));
            vita2d_draw_rectangle(80, 96, 800, 3, RGBA8(140, 150, 185, 170));

            vita2d_pgf_draw_text(font, 115, 138, RGBA8(0, 240, 215, 255), 1.05f, "PS VITA PORT TEAM");
            vita2d_draw_rectangle(115, 146, 730, 2, RGBA8(255, 255, 255, 45));

            vita2d_pgf_draw_text(font, 125, 188, RGBA8(255, 255, 255, 255), 1.35f, "Lorecraft80");
            vita2d_pgf_draw_text(font, 360, 186, RGBA8(200, 208, 225, 235), 1.00f, "Project Lead, Porting, Assets & PS Vita Testing");

            vita2d_pgf_draw_text(font, 125, 236, RGBA8(255, 255, 255, 255), 1.35f, "Gemini");
            vita2d_pgf_draw_text(font, 360, 234, RGBA8(200, 208, 225, 235), 1.00f, "C++ Engine, V-Slice Compatibility & Tools");

            vita2d_pgf_draw_text(font, 115, 298, RGBA8(255, 215, 90, 255), 1.05f, "ORIGINAL GAME");
            vita2d_draw_rectangle(115, 306, 730, 2, RGBA8(255, 255, 255, 45));

            vita2d_pgf_draw_text(font, 125, 346, RGBA8(255, 255, 255, 255), 1.20f, "The Funkin' Crew");
            vita2d_pgf_draw_text(font, 360, 345, RGBA8(200, 208, 225, 235), 1.00f, "Friday Night Funkin' (V-Slice)");

            vita2d_pgf_draw_text(font, 115, 404, RGBA8(165, 185, 235, 255), 1.00f, "BUILT WITH");
            vita2d_draw_rectangle(115, 412, 730, 2, RGBA8(255, 255, 255, 45));
            vita2d_pgf_draw_text(font, 125, 448, RGBA8(200, 208, 225, 230), 0.96f, "VitaSDK  |  libvita2d  |  SDL2  |  libvorbis  |  nlohmann/json");

            // Footer
            vita2d_draw_rectangle(0, 492, 960, 52, RGBA8(0, 0, 0, 200));
            vita2d_pgf_draw_text(font, 285, 525, RGBA8(185, 195, 215, 230), 0.95f, "Friday Night Funkin' - Unofficial PS Vita Port");

            if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 3. STORY MODE MENU
        // ==========================================
        if (state == GameState::STORY_MENU) {
            if (selectedDiff > 2) selectedDiff = 2;
            uiTimer += dtMs;
            if (justBtn & SCE_CTRL_UP) {
                selectedWeek = (selectedWeek - 1 + (int)weeks.size()) % (int)weeks.size();
                mixer.playSfx(sfx_scroll);
            }
            if (justBtn & SCE_CTRL_DOWN) {
                selectedWeek = (selectedWeek + 1) % (int)weeks.size();
                mixer.playSfx(sfx_scroll);
            }
            if (justBtn & SCE_CTRL_LEFT) {
                selectedDiff = (selectedDiff + 2) % 3;
                mixer.playSfx(sfx_scroll);
            }
            if (justBtn & SCE_CTRL_RIGHT) {
                selectedDiff = (selectedDiff + 1) % 3;
                mixer.playSfx(sfx_scroll);
            }
            if (justBtn & SCE_CTRL_CIRCLE) {
                mixer.playSfx(sfx_cancel);
                fadeAlpha = 200.0f;
                state = GameState::MAIN_MENU;
                continue;
            }
            bool storyTouchStart = false;
            if (justTouched && !backPending) {
                float tx = (float)touch.report[0].x * 960.0f / 1920.0f;
                float ty = (float)touch.report[0].y * 544.0f / 1088.0f;
                bool onBack = (tx >= 835.0f && ty >= 425.0f);
                bool onDiffL = (ty >= 340.0f && ty <= 430.0f && tx >= 655.0f && tx <= 725.0f);
                bool onDiffR = (ty >= 340.0f && ty <= 430.0f && tx >= 885.0f && tx <= 955.0f);
                if (!onBack && !onDiffL && !onDiffR) storyTouchStart = true;
            }
            if (!backPending && ((justBtn & SCE_CTRL_CROSS) || storyTouchStart)) {
                mixer.playSfx(sfx_confirm);
                isStoryPlaylist = true;
                storyQueue = weeks[selectedWeek].songs;
                storyQueueIdx = 0;

                for (int i = 0; i < (int)songs.size(); i++) {
                    if (songs[i].id == storyQueue[0]) { selectedSong = i; break; }
                }
                prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                continue;
            }

            static std::map<std::string, vita2d_texture*> weekTitleCache;
            auto getStoryProp = [&](const std::string &propName) -> SparrowAtlas* {
                if (propName.empty()) return nullptr;
                auto itC = storyPropCache.find(propName);
                if (itC != storyPropCache.end() && itC->second != nullptr) return itC->second;
                // Libera vecchi sfidanti non piu' usati per non saturare la VRAM su PS Vita
                if (propName != "bf" && propName != "gf" && propName != "pico-player" && propName != "nene") {
                    vita2d_wait_rendering_done();
                    for (auto it = storyPropCache.begin(); it != storyPropCache.end(); ) {
                        const std::string &k = it->first;
                        if (k != "bf" && k != "gf" && k != "pico-player" && k != "nene") {
                            if (it->second) { it->second->free(); delete it->second; }
                            it = storyPropCache.erase(it);
                        } else {
                            ++it;
                        }
                    }
                }
                std::string base = (propName.find('/') != std::string::npos)
                    ? resolveImageBase(propName, "shared")
                    : (getAssetRoot() + "/images/storymenu/props/" + propName);
                if (!base.empty() && fileExists(base + ".png") && fileExists(base + ".xml")) {
                    SparrowAtlas *a = new SparrowAtlas();
                    if (a->load((base + ".png").c_str(), (base + ".xml").c_str())) {
                        storyPropCache[propName] = a;
                        return a;
                    }
                    delete a;
                }
                return nullptr;
            };

            auto getWeekTitleTex = [&](int idx) -> vita2d_texture* {
                if (idx < 0 || idx >= (int)weeks.size()) return nullptr;
                const std::string &id = weeks[idx].id;
                if (weekTitleCache.find(id) == weekTitleCache.end()) {
                    std::string p1 = getAssetRoot() + "/images/storymenu/titles/" + id + ".png";
                    std::string p2 = getAssetRoot() + "/images/" + weeks[idx].titleAsset + ".png";
                    std::string chosen = fileExists(p1) ? p1 : (fileExists(p2) ? p2 : "");
                    weekTitleCache[id] = !chosen.empty() ? loadPngVfs(chosen) : nullptr;
                }
                return weekTitleCache[id];
            };
            std::string wkId = weeks[selectedWeek].id;

            // Touch su Back button e frecce difficolta' nello Story Mode
            if (justTouched && !backPending) {
                float tx = (float)touch.report[0].x * 960.0f / 1920.0f;
                float ty = (float)touch.report[0].y * 544.0f / 1088.0f;
                if (tx >= 835.0f && ty >= 425.0f) {
                    triggerBack(GameState::MAIN_MENU);
                } else if (ty >= 340.0f && ty <= 430.0f && tx >= 655.0f && tx <= 725.0f) {
                    selectedDiff = (selectedDiff + 2) % 3;
                    storyArrowLTimer = 160.0f;
                    mixer.playSfx(sfx_scroll);
                } else if (ty >= 340.0f && ty <= 430.0f && tx >= 885.0f && tx <= 955.0f) {
                    selectedDiff = (selectedDiff + 1) % 3;
                    storyArrowRTimer = 160.0f;
                    mixer.playSfx(sfx_scroll);
                }
            }
            if (justBtn & SCE_CTRL_LEFT)  storyArrowLTimer = 160.0f;
            if (justBtn & SCE_CTRL_RIGHT) storyArrowRTimer = 160.0f;

            // Animazione fluida scorrimento Week e punteggio LEVEL SCORE
            float targetScrollY = (float)selectedWeek * 84.0f;
            storyScrollY += (targetScrollY - storyScrollY) * std::min(1.0f, dtMs * 0.015f);
            float targetWkScore = (float)weekHighScores[wkId];
            storyDispScore += (targetWkScore - storyDispScore) * std::min(1.0f, dtMs * 0.018f);
            if (std::fabs(targetWkScore - storyDispScore) < 1.0f) storyDispScore = targetWkScore;

            std::string oppProp = weeks[selectedWeek].oppPropAsset;
            if (oppProp.empty()) {
                if (wkId == "week1") oppProp = "dad";
                else if (wkId == "week2") oppProp = "spooky";
                else if (wkId == "week3") oppProp = "pico";
                else if (wkId == "week4") oppProp = "mom";
                else if (wkId == "week5") oppProp = "parents-xmas";
                else if (wkId == "week6") oppProp = "senpai";
                else if (wkId == "week7") oppProp = "tankman";
                else if (wkId == "weekend1") oppProp = "darnell";
                else if (wkId == "sserafim") oppProp = "spaghetti";
            }
            std::string bfPropName = !weeks[selectedWeek].bfPropAsset.empty()
                ? weeks[selectedWeek].bfPropAsset
                : (wkId == "weekend1" ? "pico-player" : "bf");
            std::string gfPropName = !weeks[selectedWeek].gfPropAsset.empty()
                ? weeks[selectedWeek].gfPropAsset
                : (wkId == "weekend1" ? "nene" : "gf");

            SparrowAtlas *propOpp = getStoryProp(oppProp);
            SparrowAtlas *propBf  = getStoryProp(bfPropName);
            SparrowAtlas *propGf  = getStoryProp(gfPropName);

            vita2d_start_drawing();
            vita2d_clear_screen();

            // Barra superiore nera: LEVEL SCORE animato a sinistra, nome Week a destra
            vita2d_pgf_draw_textf(font, 36, 28, RGBA8(255, 255, 255, 255), 0.95f, "LEVEL SCORE: %d", (int)std::round(storyDispScore));
            std::string wkNameUp = weeks[selectedWeek].name;
            for (auto &c : wkNameUp) c = (char)toupper(c);
            float nameW = (float)vita2d_pgf_text_width(font, 0.95f, wkNameUp.c_str());
            vita2d_pgf_draw_text(font, 924.0f - nameW, 28, RGBA8(185, 185, 195, 255), 0.95f, wkNameUp.c_str());

            // Banner giallo ufficiale con i 3 personaggi animati
            vita2d_draw_rectangle(0, 42, 960, 260, RGBA8(249, 207, 81, 255));
            auto drawPropCentered = [&](SparrowAtlas *at, float cx, float bottomY, float maxH, float fps) {
                if (!at || !at->tex) return;
                std::string pref = at->anims.empty() ? std::string("") : at->findBestPrefix("idle");
                if (pref.empty() && !at->anims.empty()) pref = at->anims.begin()->first;
                int f = (int)((uiTimer / 1000.0f) * fps);
                const SubTexture *st = pref.empty() ? nullptr : at->getFrame(pref, f, true);
                if (!st && !at->anims.empty()) {
                    const auto &vec = at->anims.begin()->second;
                    if (!vec.empty()) st = &vec[(size_t)f % vec.size()];
                }
                if (!st) {
                    int tw = vita2d_texture_get_width(at->tex);
                    int th = vita2d_texture_get_height(at->tex);
                    float sc = std::min(maxH / std::max(1, th), 240.0f / std::max(1, tw));
                    vita2d_draw_texture_scale(at->tex, cx - (tw * sc) * 0.5f, bottomY - (th * sc), sc, sc);
                    return;
                }
                float fw = (float)(st->frameW > 0 ? st->frameW : st->w) * at->atlasScale;
                float fh = (float)(st->frameH > 0 ? st->frameH : st->h) * at->atlasScale;
                float sc = std::min(maxH / std::max(1.0f, fh), 240.0f / std::max(1.0f, fw));
                if (!pref.empty()) {
                    at->drawFrame(pref, f, cx - (fw * sc) * 0.5f, bottomY - (fh * sc), sc, sc, false, true);
                } else {
                    vita2d_draw_texture_part_scale(at->tex, cx - (fw * sc) * 0.5f, bottomY - (fh * sc), st->x, st->y, st->w, st->h, sc * at->atlasScale, sc * at->atlasScale);
                }
            };
            drawPropCentered(propOpp, 200.0f, 294.0f, 235.0f, 24.0f);
            drawPropCentered(propBf,  480.0f, 294.0f, 215.0f, 24.0f);
            drawPropCentered(propGf,  760.0f, 294.0f, 225.0f, 24.0f);

            // Parte inferiore: TRACKS a sinistra, Titolo Week al centro, Difficolta' a destra
            vita2d_pgf_draw_text(font, 35, 342, RGBA8(229, 87, 119, 255), 1.05f, "TRACKS");
            for (size_t t = 0; t < weeks[selectedWeek].songs.size(); t++) {
                vita2d_pgf_draw_textf(font, 35, 375 + t * 28, RGBA8(255, 160, 185, 255), 0.92f, "- %s", weeks[selectedWeek].songs[t].c_str());
            }

            // Lista Week scorrevole verticalmente sotto il banner giallo
            vita2d_enable_clipping();
            vita2d_set_clip_rectangle(280, 304, 670, 544);
            for (int w = 0; w < (int)weeks.size(); w++) {
                float wy = 345.0f + (w * 84.0f) - storyScrollY;
                if (wy < 250.0f || wy > 560.0f) continue;
                bool isSel = (w == selectedWeek);
                vita2d_texture *wtex = getWeekTitleTex(w);
                if (wtex) {
                    int tw = vita2d_texture_get_width(wtex);
                    int th = vita2d_texture_get_height(wtex);
                    float tScale = std::min(275.0f / (float)tw, 68.0f / (float)th);
                    uint32_t tint = isSel ? (uint32_t)RGBA8(255, 255, 255, 255) : (uint32_t)RGBA8(150, 150, 150, 145);
                    vita2d_draw_texture_tint_scale(wtex, 475.0f - (tw * tScale) * 0.5f, wy, tScale, tScale, tint);
                } else {
                    alphabet.drawCentered(weeks[w].id, 475.0f, wy + 8.0f, isSel ? 0.68f : 0.56f, uiTimer);
                }
            }
            vita2d_disable_clipping();

            // Difficolta' con frecce blu ufficiali (arrows.xml)
            if (tex_fpDiff[selectedDiff]) {
                int dw = vita2d_texture_get_width(tex_fpDiff[selectedDiff]);
                int dh = vita2d_texture_get_height(tex_fpDiff[selectedDiff]);
                float dScale = std::min(158.0f / (float)dw, 46.0f / (float)dh);
                vita2d_draw_texture_scale(tex_fpDiff[selectedDiff], 805.0f - (dw * dScale) * 0.5f, 365.0f, dScale, dScale);
            }
            if (!atlas_storyArrows.anims.empty()) {
                atlas_storyArrows.drawFrame(storyArrowLTimer > 0.0f ? "leftConfirm" : "leftIdle", 0, 678.0f, 354.0f, 0.72f, 0.72f, false, false);
                atlas_storyArrows.drawFrame(storyArrowRTimer > 0.0f ? "rightConfirm" : "rightIdle", 0, 898.0f, 354.0f, 0.72f, 0.72f, false, false);
            }
            drawBackButton();

            vita2d_draw_rectangle(0, 508, 960, 36, RGBA8(20, 20, 30, 220));
            

            if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 4. FREEPLAY MENU (Stile V-Slice con capsule, DJ Boyfriend e artwork Daddy Dearest)
        // ==========================================
        if (state != GameState::FREEPLAY_MENU) wasInFreeplay = false;
        if (state == GameState::FREEPLAY_MENU) {
            if (!wasInFreeplay) {
                wasInFreeplay = true;
                djState = "Intro";
                djStateTimer = 0.0f;
                djAfkTimer = 0.0f;
                fpIntroTimer = 0.0f;
                fpPreviewSongIdx = -1;
                fpPreviewDelay = 380.0f;
            }
            uiTimer += dtMs;
            djStateTimer += dtMs;
            djAfkTimer += dtMs;
            fpIntroTimer += dtMs;
            freeplayScrollY += ((float)selectedSong - freeplayScrollY) * std::min(1.0f, dtMs * 0.016f);

            // Preview audio automatico dopo ~350ms fermo sul brano selezionato
            if (!backPending && menuConfirmTimer <= 0.0f && selectedSong >= 0 && selectedSong < (int)songs.size()) {
                if (fpPreviewSongIdx != selectedSong) {
                    fpPreviewDelay -= dtMs;
                    if (fpPreviewDelay <= 0.0f) {
                        fpPreviewSongIdx = selectedSong;
                        std::string sid = songs[selectedSong].id;
                        std::string pInst = getAssetRoot() + "/songs/" + sid + "/Inst.ogg";
                        if (!fileExists(pInst)) pInst = getAssetRoot() + "/songs/" + sid + "/Inst-pico.ogg";
                        if (fileExists(pInst)) {
                            mixer.playBgm(pInst.c_str(), true);
                            fpPlayingPreview = true;
                        }
                    }
                }
            }

            // Macchina a stati animazioni DJ Boyfriend (Intro a 15 FPS ben visibile -> Idle -> AFK dopo 45s)
            if (!atlas_fpDJ.anims.empty()) {
                std::string curPref = atlas_fpDJ.anims.count(djState) ? djState : std::string("Idle");
                int maxFrames = atlas_fpDJ.anims.count(curPref) ? (int)atlas_fpDJ.anims[curPref].size() : 14;
                float animFps = (djState == "Intro") ? 15.0f : 24.0f;
                float effTimer = (djState == "Intro") ? std::max(0.0f, djStateTimer - 140.0f) : djStateTimer;
                int curFrame = (int)((effTimer / 1000.0f) * animFps);
                if (djState == "Intro" && curFrame >= maxFrames) {
                    djState = "Idle";
                    djStateTimer = 0.0f;
                } else if (djState == "Fist Pump" && curFrame >= maxFrames) {
                    djState = "Idle";
                    djStateTimer = 0.0f;
                } else if (djState == "Idle" && djAfkTimer >= 45000.0f) {
                    djState = "AFK";
                    djStateTimer = 0.0f;
                }
            }

            if (menuConfirmTimer > 0.0f) {
                menuConfirmTimer -= dtMs;
                if (menuConfirmTimer <= 0.0f) {
                    isStoryPlaylist = false;
                    wasInFreeplay = false;
                    fpPlayingPreview = false;
                    djState = "Intro";
                    djStateTimer = 0.0f;
                    prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                    continue;
                }
            } else if (!backPending) {
                bool anyInput = false;
                int prevSel = selectedSong;
                int totalFpItems = (int)songs.size() + 1; // -1 = Random, 0..N-1 = songs
                if (justBtn & SCE_CTRL_UP) {
                    int cur = selectedSong + 1;
                    cur = (cur - 1 + totalFpItems) % totalFpItems;
                    selectedSong = cur - 1;
                    mixer.playSfx(sfx_scroll);
                    anyInput = true;
                }
                if (justBtn & SCE_CTRL_DOWN) {
                    int cur = selectedSong + 1;
                    cur = (cur + 1) % totalFpItems;
                    selectedSong = cur - 1;
                    mixer.playSfx(sfx_scroll);
                    anyInput = true;
                }
                if (justBtn & SCE_CTRL_LEFT) {
                    selectedDiff = (selectedDiff + 4) % 5;
                    fpArrowLTimer = 160.0f;
                    mixer.playSfx(sfx_scroll);
                    anyInput = true;
                }
                if (justBtn & SCE_CTRL_RIGHT) {
                    selectedDiff = (selectedDiff + 1) % 5;
                    fpArrowRTimer = 160.0f;
                    mixer.playSfx(sfx_scroll);
                    anyInput = true;
                }
                if (justBtn & SCE_CTRL_CROSS) {
                    if (selectedSong < 0 && !songs.empty()) {
                        selectedSong = (int)(sceKernelGetProcessTimeWide() % songs.size());
                    }
                    mixer.playSfx(sfx_confirm);
                    djState = "Confirm";
                    djStateTimer = 0.0f;
                    menuConfirmTimer = 520.0f;
                    anyInput = true;
                }
                if (justBtn & SCE_CTRL_CIRCLE) {
                    triggerBack(GameState::MAIN_MENU);
                    anyInput = true;
                }
                if (justBtn & SCE_CTRL_SELECT) {
                    songs = scanAvailableSongs();
                    selectedSong = 0;
                    fpPreviewSongIdx = -1;
                    fpPreviewDelay = 350.0f;
                    mixer.playSfx(sfx_scroll);
                    anyInput = true;
                }
                if (justTouched) {
                    float tx = (float)touch.report[0].x * 960.0f / 1920.0f;
                    float ty = (float)touch.report[0].y * 544.0f / 1088.0f;
                    anyInput = true;
                    if (tx >= 835.0f && ty >= 425.0f) {
                        triggerBack(GameState::MAIN_MENU);
                    } else if (ty >= 42.0f && ty <= 118.0f && tx >= 18.0f && tx <= 95.0f) {
                        selectedDiff = (selectedDiff + 4) % 5;
                        fpArrowLTimer = 160.0f;
                        mixer.playSfx(sfx_scroll);
                    } else if (ty >= 42.0f && ty <= 118.0f && tx >= 215.0f && tx <= 298.0f) {
                        selectedDiff = (selectedDiff + 1) % 5;
                        fpArrowRTimer = 160.0f;
                        mixer.playSfx(sfx_scroll);
                    } else if (tx <= 290.0f && ty >= 180.0f) {
                        djState = "Fist Pump";
                        djStateTimer = 0.0f;
                        mixer.playSfx(sfx_scroll);
                    } else if (tx >= 295.0f && tx <= 695.0f && ty >= 45.0f) {
                        int tappedIdx = (int)std::round(freeplayScrollY + (ty - 210.0f) / 80.0f);
                        if (tappedIdx >= -1 && tappedIdx < (int)songs.size()) {
                            if (tappedIdx == selectedSong) {
                                if (selectedSong < 0 && !songs.empty()) {
                                    selectedSong = (int)(sceKernelGetProcessTimeWide() % songs.size());
                                }
                                mixer.playSfx(sfx_confirm);
                                djState = "Confirm";
                                djStateTimer = 0.0f;
                                menuConfirmTimer = 520.0f;
                            } else {
                                selectedSong = tappedIdx;
                                mixer.playSfx(sfx_scroll);
                            }
                        }
                    }
                }
                if (selectedSong != prevSel) {
                    fpPreviewDelay = 350.0f;
                }
                if (anyInput) {
                    djAfkTimer = 0.0f;
                    if (djState == "AFK") {
                        djState = "Idle";
                        djStateTimer = 0.0f;
                    }
                }
            }

            // Cache statiche per icone pixel e copertine album
            static std::map<std::string, SparrowAtlas*> fpPixelIconCache;
            static std::map<std::string, vita2d_texture*> fpAlbumCache;
            static std::map<std::string, SparrowAtlas*> fpAlbumTextCache;

            auto getFpPixelIcon = [&](const std::string &opp) -> SparrowAtlas* {
                std::string k = opp;
                for (auto &c : k) c = (char)tolower(c);
                if (k.find("dad") == 0) k = "dad";
                else if (k.find("spooky") == 0) k = "spooky";
                else if (k.find("monster") == 0) k = "monster";
                else if (k.find("pico") == 0) k = "pico";
                else if (k.find("mom") == 0) k = "mom";
                else if (k.find("parents") == 0) k = "parents-christmas";
                else if (k.find("senpai") == 0) k = "senpai";
                else if (k.find("spirit") == 0) k = "spirit";
                else if (k.find("tankman") == 0) k = "tankman";
                else if (k.find("darnell") == 0) k = "darnell";
                else if (k.find("gf") == 0) k = "gf";
                else if (k.find("sserafim") != std::string::npos || k.find("kazuha") != std::string::npos) k = "sserafim-kazuha";
                else if (k.find("bf") == 0) k = "bf";
                if (fpPixelIconCache.count(k)) return fpPixelIconCache[k];
                std::string base = getAssetRoot() + "/images/freeplay/icons/" + k + "pixel";
                if (fileExists(base + ".png") && fileExists(base + ".xml")) {
                    SparrowAtlas *a = new SparrowAtlas();
                    if (a->load((base + ".png").c_str(), (base + ".xml").c_str())) {
                        fpPixelIconCache[k] = a;
                        return a;
                    }
                    delete a;
                }
                fpPixelIconCache[k] = nullptr;
                return nullptr;
            };

            auto getSongAlbumId = [&](const SongEntry &se) -> std::string {
                std::string st = se.stage;
                std::string id = se.id;
                if (id.find("spaghetti") != std::string::npos || st.find("sserafim") != std::string::npos) return "spaghetti";
                if (st.find("phillyStreets") != std::string::npos || id == "darnell" || id == "lit-up" || id == "2hot" || id == "blazin") return "volume3";
                if (st.find("tankman") != std::string::npos || id == "ugh" || id == "guns" || id == "stress") return "volume2";
                if (st.find("school") != std::string::npos || st.find("mall") != std::string::npos) return "volume2";
                return "volume1";
            };

            auto getAlbumTex = [&](const std::string &alb) -> vita2d_texture* {
                if (fpAlbumCache.count(alb)) return fpAlbumCache[alb];
                std::string p1 = getAssetRoot() + "/images/freeplay/albumRoll/" + alb + ".png";
                fpAlbumCache[alb] = fileExists(p1) ? loadPngVfs(p1) : nullptr;
                return fpAlbumCache[alb];
            };
            auto getAlbumTextAt = [&](const std::string &alb) -> SparrowAtlas* {
                if (fpAlbumTextCache.count(alb)) return fpAlbumTextCache[alb];
                std::string base = getAssetRoot() + "/images/freeplay/albumRoll/" + alb + "-text";
                if (fileExists(base + ".png") && fileExists(base + ".xml")) {
                    SparrowAtlas *a = new SparrowAtlas();
                    if (a->load((base + ".png").c_str(), (base + ".xml").c_str())) {
                        fpAlbumTextCache[alb] = a;
                        return a;
                    }
                    delete a;
                }
                fpAlbumTextCache[alb] = nullptr;
                return nullptr;
            };

            std::string curKey = (selectedSong >= 0 && selectedSong < (int)songs.size())
                ? (songs[selectedSong].id + "_" + diffKeys[selectedDiff]) : std::string("");
            float targetSc = curKey.empty() ? 0.0f : (float)songHighScores[curKey];
            float targetPct = curKey.empty() ? 0.0f : (float)songClearPct[curKey];
            fpDispScore += (targetSc - fpDispScore) * std::min(1.0f, dtMs * 0.018f);
            fpDispPct   += (targetPct - fpDispPct) * std::min(1.0f, dtMs * 0.018f);
            if (std::fabs(targetSc - fpDispScore) < 1.0f) fpDispScore = targetSc;
            if (std::fabs(targetPct - fpDispPct) < 0.5f) fpDispPct = targetPct;

            vita2d_start_drawing();
            vita2d_clear_screen();

            // 1. Sfondo destro con Daddy Dearest & GF a piena altezza
            if (tex_menuDesat) vita2d_draw_texture_tint_scale(tex_menuDesat, -32.0f, 0.0f, 1.05f, 1.05f, RGBA8(42, 42, 92, 255));
            if (tex_fpWeek1) {
                int bw = vita2d_texture_get_width(tex_fpWeek1);
                int bh = vita2d_texture_get_height(tex_fpWeek1);
                float bgSc = 516.0f / std::max(1.0f, (float)bh);
                float bgX = 960.0f - (float)bw * bgSc + 28.0f;
                vita2d_draw_texture_scale(tex_fpWeek1, bgX, 32.0f, bgSc, bgSc);
            }

            // 2. Card sinistra con animazione iniziale (entra rosa mentre BF cade, poi diventa gialla)
            float cardSlideT = std::min(1.0f, fpIntroTimer / 280.0f);
            float easeOut = 1.0f - (1.0f - cardSlideT) * (1.0f - cardSlideT);
            float cardOffX = (1.0f - easeOut) * (-340.0f);
            bool cardYellow = (fpIntroTimer >= 480.0f);
            uint32_t cardTint = cardYellow ? (uint32_t)RGBA8(255, 212, 74, 255) : (uint32_t)RGBA8(255, 130, 175, 255);

            if (tex_pinkBack) vita2d_draw_texture_tint_scale(tex_pinkBack, -62.0f + cardOffX, 32.0f, 0.86f, 1.05f, cardTint);
            else vita2d_draw_rectangle(cardOffX, 32, 315, 512, cardTint);

            // Scritte scorrevoli dietro DJ Boyfriend (compaiono quando la card diventa gialla, tagliate esattamente sul bordo diagonale!)
            if (cardYellow) {
                float txtReveal = std::min(1.0f, (fpIntroTimer - 480.0f) / 320.0f);
                float txtSlideX = (1.0f - txtReveal) * (-260.0f);
                const char *bgTexts[6] = {
                    "HOT BLOODED IN MORE WAYS THAN ONE   HOT BLOODED IN MORE WAYS THAN ONE   ",
                    "BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   ",
                    "PROTECT YO NUTS   PROTECT YO NUTS   PROTECT YO NUTS   PROTECT YO NUTS   ",
                    "BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   ",
                    "HOT BLOODED IN MORE WAYS THAN ONE   HOT BLOODED IN MORE WAYS THAN ONE   ",
                    "BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   BOYFRIEND   "
                };
                vita2d_enable_clipping();
                for (int r = 0; r < 6; r++) {
                    float ry = 154.0f + r * 58.0f;
                    // Bordo destro diagonale della card gialla a questa altezza ry
                    int clipRight = (int)(264.0f + (ry - 32.0f) * 0.125f);
                    vita2d_set_clip_rectangle(0, (int)(ry - 32), clipRight, (int)(ry + 16));
                    float dir = (r % 2 == 0) ? 1.0f : -1.0f;
                    float shift = std::fmod(uiTimer * 0.045f * dir, 260.0f);
                    if (shift > 0.0f) shift -= 260.0f;
                    uint32_t col = (r % 2 == 0) ? (uint32_t)RGBA8(255, 245, 200, (uint8_t)(145 * txtReveal))
                                                : (uint32_t)RGBA8(230, 158, 30, (uint8_t)(175 * txtReveal));
                    if (r % 2 == 1) vita2d_draw_rectangle(0, ry - 26, (float)clipRight, 34, RGBA8(248, 196, 48, (uint8_t)(100 * txtReveal)));
                    if (pixelFont) vita2d_font_draw_text(pixelFont, shift + txtSlideX, ry, col, 19, bgTexts[r]);
                    else vita2d_pgf_draw_text(font, shift + txtSlideX, ry, col, 1.1f, bgTexts[r]);
                }
                vita2d_disable_clipping();
            }

            // 3. DJ Boyfriend a grandezza piena con caduta Intro ben visibile e animazione Idle esatta
            if (!atlas_fpDJ.anims.empty()) {
                std::string idlePref = atlas_fpDJ.anims.count("Idle") ? std::string("Idle") : atlas_fpDJ.anims.begin()->first;
                const SubTexture *idleSt = atlas_fpDJ.getFrame(idlePref, 0, true);
                float visH = idleSt ? std::max(1.0f, (float)idleSt->h) : 89.0f;
                float visW = idleSt ? std::max(1.0f, (float)idleSt->w) : 79.0f;
                float djSc = 300.0f / visH;
                float anchorX = idleSt ? ((float)(-idleSt->frameX) + visW * 0.5f) : 76.0f;
                float anchorY = idleSt ? ((float)(-idleSt->frameY) + visH) : 207.0f;

                std::string djPref = atlas_fpDJ.anims.count(djState) ? djState : idlePref;
                float animFps = (djPref == "Intro") ? 15.0f : 24.0f;
                float effTimer = (djPref == "Intro") ? std::max(0.0f, djStateTimer - 140.0f) : djStateTimer;
                int djFrame = (int)((effTimer / 1000.0f) * animFps);
                bool djLoop = (djPref == "Idle" || djPref == "AFK");
                float djX = 150.0f - anchorX * djSc + cardOffX;
                float djY = 540.0f - anchorY * djSc;
                atlas_fpDJ.drawFrame(djPref, djFrame, djX, djY, djSc, djSc, false, djLoop);
            }

            // 4. Selettore difficolta' (5 livelli: Easy, Normal, Hard, Erect, Nightmare) + 5 pallini da sinistra
            if (selectedDiff == 4 && !atlas_fpDiffNightmare.anims.empty()) {
                std::string np = atlas_fpDiffNightmare.anims.begin()->first;
                const SubTexture *nst = atlas_fpDiffNightmare.getFrame(np, 0, true);
                float nw = nst ? (float)(nst->frameW > 0 ? nst->frameW : nst->w) : 211.0f;
                float nh = nst ? (float)(nst->frameH > 0 ? nst->frameH : nst->h) : 74.0f;
                float nSc = std::min(156.0f / std::max(1.0f, nw), 48.0f / std::max(1.0f, nh));
                int nf = (int)((uiTimer / 1000.0f) * 24.0f);
                atlas_fpDiffNightmare.drawFrame(np, nf, 152.0f - (nw * nSc) * 0.5f, 50.0f, nSc, nSc, false, true);
            } else if (selectedDiff < 4 && tex_fpDiff[selectedDiff]) {
                int dw = vita2d_texture_get_width(tex_fpDiff[selectedDiff]);
                int dh = vita2d_texture_get_height(tex_fpDiff[selectedDiff]);
                float dScale = std::min(150.0f / (float)dw, 44.0f / (float)dh);
                vita2d_draw_texture_scale(tex_fpDiff[selectedDiff], 152.0f - (dw * dScale) * 0.5f, 52.0f, dScale, dScale);
            }
            if (!atlas_storyArrows.anims.empty()) {
                atlas_storyArrows.drawFrame(fpArrowLTimer > 0.0f ? "leftConfirm" : "leftIdle", 0, 42.0f, 42.0f, 0.68f, 0.68f, false, false);
                atlas_storyArrows.drawFrame(fpArrowRTimer > 0.0f ? "rightConfirm" : "rightIdle", 0, 234.0f, 42.0f, 0.68f, 0.68f, false, false);
            }
            for (int d = 0; d < 5; d++) {
                float dx = 112.0f + d * 20.0f;
                bool activeDot = (d == selectedDiff);
                vita2d_draw_fill_circle(dx, 114.0f, activeDot ? 5.0f : 4.0f, activeDot ? RGBA8(255, 255, 255, 255) : RGBA8(25, 25, 35, 210));
                if (!activeDot) vita2d_draw_fill_circle(dx, 114.0f, 2.2f, RGBA8(255, 212, 74, 220));
            }

            // 5. Capsule ufficiali delle canzoni con proporzioni native (senza tagli!)
            const char *bigDigitNames[10] = {"ZERO","ONE","TWO","THREE","FOUR","FIVE","SIX","SEVEN","EIGHT","NINE"};
            for (int i = -1; i < (int)songs.size(); i++) {
                float rel = (float)i - freeplayScrollY;
                float y = 210.0f + rel * 80.0f;
                if (y < 40.0f || y > 510.0f) continue;
                bool sel = (i == selectedSong);
                float archX = std::fabs(rel) * 14.0f;
                float capX = (sel ? 300.0f : 316.0f) + archX;
                float capSc = 0.56f;
                float capW = 612.0f * capSc; // ~343 px
                float capH = 132.0f * capSc; // ~74 px

                if (!atlas_fpCapsule.anims.empty()) {
                    std::string cp = sel ? "mp3 capsule w backing" : "mp3 capsule w backing NOT SELECTED";
                    if (!atlas_fpCapsule.anims.count(cp)) cp = atlas_fpCapsule.anims.begin()->first;
                    int cFrame = (int)((uiTimer / 1000.0f) * 24.0f);
                    atlas_fpCapsule.drawFrame(cp, cFrame, capX, y, capSc, capSc, false, true);
                } else {
                    vita2d_draw_rectangle(capX - 2, y - 2, capW + 4, capH + 4, sel ? RGBA8(0, 230, 255, 240) : RGBA8(20, 20, 35, 220));
                    vita2d_draw_rectangle(capX, y, capW, capH, sel ? RGBA8(48, 56, 82, 245) : RGBA8(32, 35, 50, 220));
                }

                if (i == -1) {
                    vita2d_pgf_draw_text(font, capX + 68, y + 35, sel ? RGBA8(220, 252, 255, 255) : RGBA8(185, 195, 215, 255), 0.96f, "Random");
                    continue;
                }

                // Icona pixel animata leggermente piu' grande a sinistra della capsula
                SparrowAtlas *pIcon = getFpPixelIcon(songs[i].opponent);
                if (pIcon && !pIcon->anims.empty()) {
                    std::string ip = (sel && menuConfirmTimer > 0.0f && pIcon->anims.count("confirm")) ? "confirm" : "idle";
                    if (!pIcon->anims.count(ip)) ip = pIcon->anims.begin()->first;
                    const SubTexture *ist = pIcon->getFrame(ip, 0, true);
                    float iw = ist ? (float)(ist->frameW > 0 ? ist->frameW : ist->w) : 32.0f;
                    float ih = ist ? (float)(ist->frameH > 0 ? ist->frameH : ist->h) : 32.0f;
                    float iSc = std::min(62.0f / std::max(1.0f, iw), 62.0f / std::max(1.0f, ih));
                    int iFrame = (int)((uiTimer / 1000.0f) * 12.0f);
                    pIcon->drawFrame(ip, iFrame, capX + 4.0f, y + 36.0f - (ih * iSc) * 0.5f, iSc, iSc, false, true);
                } else {
                    vita2d_texture *ic = getCharIcon(songs[i].opponent);
                    if (ic) {
                        int fullW = vita2d_texture_get_width(ic);
                        int fullH = vita2d_texture_get_height(ic);
                        int frameW = (fullW >= fullH * 2) ? (fullW / 2) : fullW;
                        float iconSc = std::min(58.0f / (float)frameW, 58.0f / (float)fullH);
                        vita2d_draw_texture_part_scale(ic, capX + 2.0f, y + 36.0f - (fullH * iconSc) * 0.5f, 0, 0, frameW, fullH, iconSc, iconSc);
                    }
                }

                // Titolo canzone con scorrimento marquee dentro il display della capsula
                {
                    float maxTitleW = capW - 154.0f;
                    float textW = (float)vita2d_pgf_text_width(font, 0.94f, songs[i].title.c_str());
                    float scrollOff = 0.0f;
                    if (sel && textW > maxTitleW) {
                        float overflow = textW - maxTitleW + 12.0f;
                        float phase = 0.5f - 0.5f * std::cos(uiTimer * 0.0018f);
                        scrollOff = phase * overflow;
                    }
                    vita2d_enable_clipping();
                    vita2d_set_clip_rectangle((int)(capX + 62), (int)(y + 10), (int)(capX + capW - 88), (int)(y + 46));
                    vita2d_pgf_draw_text(font, capX + 66 - scrollOff, y + 35, sel ? RGBA8(220, 252, 255, 255) : RGBA8(185, 195, 215, 255), 0.94f, songs[i].title.c_str());
                    vita2d_disable_clipping();
                }

                // Rank badge di lato se completata
                std::string sk = songs[i].id + "_" + diffKeys[selectedDiff];
                int pct = songClearPct[sk];
                if (pct > 0 && !atlas_fpRanks.anims.empty()) {
                    std::string rPref = "LOSS rank";
                    if (pct >= 100) rPref = "PERFECT rank GOLD";
                    else if (pct >= 90) rPref = "EXCELLENT rank";
                    else if (pct >= 80) rPref = "GREAT rank";
                    else if (pct >= 60) rPref = "GOOD rank";
                    if (atlas_fpRanks.anims.count(rPref)) {
                        atlas_fpRanks.drawFrame(rPref, 0, capX + capW - 84.0f, y + 20.0f, 0.66f, 0.66f, false, false);
                    }
                }

                // Numero difficolta' a destra
                int diffNum = 1 + selectedDiff * 2 + (i % 3);
                if (i == 0) diffNum = 0;
                if (!atlas_fpBigNums.anims.empty()) {
                    int d0 = (diffNum / 10) % 10;
                    int d1 = diffNum % 10;
                    atlas_fpBigNums.drawFrame(bigDigitNames[d0], 0, capX + capW - 64.0f, y + 19.0f, 0.54f, 0.54f, false, false);
                    atlas_fpBigNums.drawFrame(bigDigitNames[d1], 0, capX + capW - 42.0f, y + 19.0f, 0.54f, 0.54f, false, false);
                }
            }

            // 6. Highscore + Cleared % + 7 cifre ciano in alto a destra
            if (!atlas_fpHighscore.anims.empty()) {
                int hsFrame = (int)((uiTimer / 1000.0f) * 24.0f);
                atlas_fpHighscore.drawFrame(atlas_fpHighscore.anims.begin()->first, hsFrame, 655.0f, 44.0f, 0.72f, 0.72f, false, true);
            } else {
                vita2d_pgf_draw_text(font, 665, 68, RGBA8(255, 200, 50, 255), 0.95f, "HIGHSCORE");
            }
            if (pixelFont) {
                vita2d_font_draw_text(pixelFont, 845, 58, RGBA8(255, 255, 255, 255), 11, "CLEARED");
                vita2d_font_draw_textf(pixelFont, 862, 78, RGBA8(255, 255, 255, 255), 16, "%d%%", (int)std::round(fpDispPct));
            } else {
                vita2d_pgf_draw_text(font, 848, 56, RGBA8(255, 255, 255, 255), 0.68f, "CLEARED");
                vita2d_pgf_draw_textf(font, 860, 76, RGBA8(255, 255, 255, 255), 0.9f, "%d%%", (int)std::round(fpDispPct));
            }
            char scoreBuf[16];
            snprintf(scoreBuf, sizeof(scoreBuf), "%07d", std::max(0, (int)std::round(fpDispScore)));
            for (int d = 0; d < 7; d++) {
                float dx = 682.0f + d * 29.0f;
                vita2d_draw_rectangle(dx, 86.0f, 24.0f, 36.0f, RGBA8(10, 22, 34, 210));
                char ch[2] = {scoreBuf[d], 0};
                if (pixelFont) vita2d_font_draw_text(pixelFont, dx + 4.0f, 114.0f, RGBA8(80, 245, 255, 255), 24, ch);
                else vita2d_pgf_draw_text(font, dx + 5.0f, 114.0f, RGBA8(80, 245, 255, 255), 1.25f, ch);
            }

            // 7. Stelle ufficiali (UNA sola volta, sopra la copertina dell'album) + Copertina Album inclinata
            if (!atlas_fpStars.anims.empty()) {
                std::string sp = atlas_fpStars.anims.begin()->first;
                int stFrame = (int)((uiTimer / 1000.0f) * 12.0f);
                atlas_fpStars.drawFrame(sp, stFrame, 700.0f, 188.0f, 1.10f, 1.10f, false, true);
            }
            std::string curAlb = (selectedSong >= 0 && selectedSong < (int)songs.size()) ? getSongAlbumId(songs[selectedSong]) : std::string("volume1");
            vita2d_texture *albTex = getAlbumTex(curAlb);
            if (albTex) {
                int aw = vita2d_texture_get_width(albTex);
                int ah = vita2d_texture_get_height(albTex);
                float aSc = std::min(185.0f / std::max(1.0f, (float)aw), 185.0f / std::max(1.0f, (float)ah));
                vita2d_draw_texture_scale_rotate(albTex, 775.0f, 315.0f, aSc, aSc, 0.12f);
            }
            SparrowAtlas *albTxt = getAlbumTextAt(curAlb);
            if (albTxt && !albTxt->anims.empty()) {
                std::string ap = albTxt->findBestPrefix("idle");
                if (ap.empty()) ap = albTxt->anims.begin()->first;
                int af = (int)((uiTimer / 1000.0f) * 24.0f);
                albTxt->drawFrame(ap, af, 680.0f, 372.0f, 0.65f, 0.65f, false, true);
            }

            // 8. Barra superiore nera V-Slice
            vita2d_draw_rectangle(0, 0, 960, 34, RGBA8(0, 0, 0, 245));
            vita2d_pgf_draw_text(font, 28, 24, RGBA8(255, 255, 255, 255), 0.98f, "FREEPLAY");
            vita2d_pgf_draw_text(font, 760, 24, RGBA8(255, 255, 255, 255), 0.98f, "OFFICIAL OST");

            drawBackButton();

            if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 5. DIALOGUE SCREEN
        // ==========================================
        if (state == GameState::DIALOGUE) {
            stageAnimTimer += dtMs;
            if (dialogueIdx < (int)activeDialogue.size()) {
                int fullLen = (int)activeDialogue[dialogueIdx].text.size();
                if (dialogueVisibleChars < fullLen) {
                    dialogueCharTimer += dtMs;
                    if (dialogueCharTimer >= 38.0f) {
                        dialogueCharTimer = 0.0f;
                        dialogueVisibleChars++;
                        if (isPixelStage && dialogueVisibleChars % 2 == 1) mixer.playSfx(sfx_pixelText);
                    }
                }
            }
            if ((justBtn & SCE_CTRL_CROSS) || justTouched) {
                int fullLen = (dialogueIdx < (int)activeDialogue.size()) ? (int)activeDialogue[dialogueIdx].text.size() : 0;
                if (dialogueVisibleChars < fullLen) {
                    dialogueVisibleChars = fullLen;
                } else {
                    dialogueIdx++;
                    dialogueVisibleChars = 0;
                    dialogueCharTimer = 0.0f;
                    if (dialogueIdx >= (int)activeDialogue.size()) {
                        if (isPixelStage) mixer.playSfx(sfx_textboxClick);
                        fadeAlpha = 255.0f;
                        state = GameState::GAMEPLAY;
                    } else {
                        mixer.playSfx(isPixelStage ? sfx_textboxClick : sfx_scroll);
                    }
                }
            }
            if (justBtn & (SCE_CTRL_CIRCLE | SCE_CTRL_START)) {
                fadeAlpha = 255.0f;
                state = GameState::GAMEPLAY;
            }

            vita2d_start_drawing();
            vita2d_clear_screen();
            curStage.drawLayerRange(-10000, curStage.def.gfZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
            drawAbotUnderNene();
        charGF.drawVSlice(curStage.def.gfX, curStage.def.gfY + (charGF.def.id.find("nene") == 0 ? 112.0f : (charGF.def.id == "sserafim-gf" ? 105.0f : 0.0f)), camFocusX, camFocusY, camZoom, false);
            curStage.drawLayerRange(curStage.def.gfZ, curStage.def.dadZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
            if (!opponentIsGf) charDad.drawVSlice(curStage.def.dadX, curStage.def.dadY, camFocusX, camFocusY, camZoom, false);
            curStage.drawLayerRange(curStage.def.dadZ, curStage.def.bfZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
            charBF.drawVSlice(curStage.def.bfX, curStage.def.bfY, camFocusX, camFocusY, camZoom, true);
            curStage.drawLayerRange(curStage.def.bfZ, 10000, camFocusX, camFocusY, camZoom, stageAnimTimer);

            bool drewPixelBox = false;
            if (isPixelStage) {
                vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(179, 223, 216, 110));
                if (dialogueIdx < (int)activeDialogue.size()) {
                    std::string spk = activeDialogue[dialogueIdx].speaker;
                    for (auto &c : spk) c = (char)tolower(c);
                    int pFrame = (int)((stageAnimTimer / 1000.0f) * 24.0f);
                    if (spk.find("bf") != std::string::npos || spk.find("boyfriend") != std::string::npos) {
                        if (!atlas_portBF.anims.empty()) {
                            atlas_portBF.drawFrame(atlas_portBF.anims.begin()->first, pFrame, 560.0f, 258.0f, 3.2f, 3.2f, false, false);
                        }
                    } else if (songs[selectedSong].id != "thorns" && songs[selectedSong].id != "roses") {
                        if (!atlas_portSenpai.anims.empty()) {
                            atlas_portSenpai.drawFrame(atlas_portSenpai.anims.begin()->first, pFrame, 135.0f, 168.0f, 3.2f, 3.2f, false, false);
                        }
                    }
                }
                SparrowAtlas *boxAt = &atlas_dlgPixel;
                std::string sid = songs[selectedSong].id;
                if (sid == "roses" && !atlas_dlgMad.anims.empty()) boxAt = &atlas_dlgMad;
                else if (sid == "thorns" && !atlas_dlgEvil.anims.empty()) boxAt = &atlas_dlgEvil;
                if (!boxAt->anims.empty()) {
                    std::string pref = boxAt->anims.begin()->first;
                    int bFrame = (int)((stageAnimTimer / 1000.0f) * 24.0f);
                    boxAt->drawFrame(pref, bFrame, 75.0f, 115.0f, 3.25f, 3.25f, false, false);
                    drewPixelBox = true;
                }
            }
            if (!drewPixelBox) {
                vita2d_draw_rectangle(50, 355, 860, 150, RGBA8(0, 0, 0, 230));
                vita2d_draw_rectangle(54, 359, 852, 142, RGBA8(255, 200, 220, 40));
            }

            if (dialogueIdx < (int)activeDialogue.size()) {
                const auto &dl = activeDialogue[dialogueIdx];
                std::string shown = dl.text.substr(0, std::min((size_t)dialogueVisibleChars, dl.text.size()));
                std::string t1 = shown, t2 = "", t3 = "";
                if (t1.length() > 36) {
                    size_t sp = t1.rfind(' ', 36);
                    if (sp == std::string::npos) sp = 36;
                    t2 = t1.substr(sp + 1);
                    t1 = t1.substr(0, sp);
                }
                if (t2.length() > 36) {
                    size_t sp = t2.rfind(' ', 36);
                    if (sp == std::string::npos) sp = 36;
                    t3 = t2.substr(sp + 1);
                    t2 = t2.substr(0, sp);
                }
                uint32_t txtCol = (drewPixelBox && songs[selectedSong].id != "thorns") ? RGBA8(63, 32, 33, 255) : RGBA8(255, 255, 255, 255);
                uint32_t spkCol = (drewPixelBox && songs[selectedSong].id != "thorns") ? RGBA8(160, 45, 85, 255) : RGBA8(255, 220, 80, 255);
                int tx = drewPixelBox ? 195 : 75;
                int ty = drewPixelBox ? 388 : 395;
                if (drewPixelBox && pixelFont) {
                    uint32_t shCol = (songs[selectedSong].id != "thorns") ? (uint32_t)RGBA8(216, 148, 148, 255) : (uint32_t)RGBA8(0, 0, 0, 220);
                    vita2d_font_draw_textf(pixelFont, tx + 2, ty + 2, shCol, 16, "%s", dl.speaker.c_str());
                    vita2d_font_draw_textf(pixelFont, tx, ty, spkCol, 16, "%s", dl.speaker.c_str());
                    vita2d_font_draw_text(pixelFont, tx + 2, ty + 34, shCol, 16, t1.c_str());
                    vita2d_font_draw_text(pixelFont, tx, ty + 32, txtCol, 16, t1.c_str());
                    if (!t2.empty()) {
                        vita2d_font_draw_text(pixelFont, tx + 2, ty + 58, shCol, 16, t2.c_str());
                        vita2d_font_draw_text(pixelFont, tx, ty + 56, txtCol, 16, t2.c_str());
                    }
                    if (!t3.empty()) {
                        vita2d_font_draw_text(pixelFont, tx + 2, ty + 84, shCol, 16, t3.c_str());
                        vita2d_font_draw_text(pixelFont, tx, ty + 82, txtCol, 16, t3.c_str());
                    }
                } else {
                    vita2d_pgf_draw_textf(font, tx, ty, spkCol, 1.0f, "[%s]", dl.speaker.c_str());
                    vita2d_pgf_draw_text(font, tx, ty + 36, txtCol, 0.92f, t1.c_str());
                    if (!t2.empty()) vita2d_pgf_draw_text(font, tx, ty + 68, txtCol, 0.92f, t2.c_str());
                }
                if (drewPixelBox && tex_handTextbox && dialogueVisibleChars >= (int)dl.text.size()) {
                    float bob = std::sin(stageAnimTimer * 0.01f) * 4.0f;
                    vita2d_draw_texture_scale(tex_handTextbox, 775.0f + bob, 445.0f, 3.0f, 3.0f);
                }
            }

            

            if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 6. GAME OVER (Con animazione vera "BF dies" / "BF Dead Loop")
        // ==========================================
        if (state == GameState::GAME_OVER) {
            gameOverTimer += dtMs;

            if (gameOverRetrying) {
                gameOverRetryTimer += dtMs;
                if (gameOverRetryTimer >= 2200.0f) {
                    gameOverRetrying = false;
                    prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                    continue;
                }
            } else {
                if (!gameOverConfirmed && gameOverTimer > 1800.0f) {
                    gameOverConfirmed = true;
                    mixer.playBgm("app0:/assets/sounds/gameOver.ogg", true);
                }

                if (((justBtn & SCE_CTRL_CROSS) || (touch.reportNum > 0 && gameOverTimer > 600.0f))) {
                    gameOverRetrying = true;
                    gameOverRetryTimer = 0.0f;
                    mixer.playBgm("app0:/assets/sounds/gameOverEnd.ogg", false);
                }
                if (justBtn & (SCE_CTRL_CIRCLE | SCE_CTRL_START)) {
                    mixer.stopAll();
                    mixer.playSfx(sfx_cancel);
                    mixer.playBgm(getMenuMusicPath().c_str(), true);
                    uiTimer = 0.0f;
                    state = isStoryPlaylist ? GameState::STORY_MENU : GameState::FREEPLAY_MENU;
                    continue;
                }
            }

            vita2d_start_drawing();
            vita2d_clear_screen();
            vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 255));

            if (gameOverRetrying) {
                int confirmFrame = (int)((gameOverRetryTimer / 1000.0f) * 24.0f);
                atlas_bfDeath.drawFrame("BF Dead confirm", confirmFrame, 370.0f, 165.0f, 1.45f, 1.45f, false, false);
                if (gameOverRetryTimer > 1200.0f) {
                    uint8_t fade = (uint8_t)std::min(255.0f, ((gameOverRetryTimer - 1200.0f) / 1000.0f) * 255.0f);
                    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, fade));
                }
            } else {
                int deathFrame = (int)((gameOverTimer / 1000.0f) * 24.0f);
                if (!gameOverConfirmed) {
                    atlas_bfDeath.drawFrame("BF dies", deathFrame, 370.0f, 165.0f, 1.45f, 1.45f, false, false);
                } else {
                    atlas_bfDeath.drawFrame("BF Dead Loop", deathFrame, 370.0f, 165.0f, 1.45f, 1.45f, false, true);
                }
            }

            alphabet.drawCentered("GAME OVER", 480.0f, 45.0f, 0.85f, gameOverTimer);
            vita2d_pgf_draw_text(font, 285, 515, RGBA8(200, 200, 200, 255), 0.9f, "[X / Touch] Riprova Subito   |   [O / START] Menu");
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 7. RISULTATI FINE BRANO
        // ==========================================
        if (state == GameState::VIDEO_CUTSCENE) {
            bool skipVid = (videoPlayer.elapsedMs >= 400.0f) &&
                           ((justBtn & (SCE_CTRL_CROSS | SCE_CTRL_START | SCE_CTRL_CIRCLE)) || justTouched);
            bool stillPlaying = !skipVid && videoPlayer.update(dtMs);
            if (!stillPlaying) {
                GameState nxt = videoPlayer.nextState;
                videoPlayer.close();
                SDL_LockAudio();
                mixer.bgm_playing = false;
                SDL_UnlockAudio();
                state = nxt;
                continue;
            }
            vita2d_start_drawing();
            vita2d_clear_screen();
            videoPlayer.draw();
            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        if (state == GameState::RESULTS) {
            uiTimer += dtMs;
            float tSec = uiTimer / 1000.0f;

            // Consenti di uscire solo dopo 0.8s per evitare skip accidentali sull'ultima nota
            bool exitPressed = (tSec >= 0.8f) && ((justBtn & (SCE_CTRL_CROSS | SCE_CTRL_START | SCE_CTRL_CIRCLE)) || justTouched);
            if (exitPressed) {
                resultsUI.freeAll();
                if (isStoryPlaylist && storyQueueIdx + 1 < (int)storyQueue.size()) {
                    storyQueueIdx++;
                    for (int i = 0; i < (int)songs.size(); i++) {
                        if (songs[i].id == storyQueue[storyQueueIdx]) { selectedSong = i; break; }
                    }
                    prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                    continue;
                }
                mixer.stopAll();
                mixer.playSfx(sfx_confirm);
                mixer.playBgm(getMenuMusicPath().c_str(), true);
                uiTimer = 0.0f;
                state = isStoryPlaylist ? GameState::STORY_MENU : GameState::FREEPLAY_MENU;
                continue;
            }

            vita2d_start_drawing();
            vita2d_clear_screen();

            // 1. Sfondo giallo/arancio V-Slice + strisce scorrevoli rankScroll dopo la rivelazione
            vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(254, 204, 92, 255));
            vita2d_draw_rectangle(0, 270, 960, 274, RGBA8(251, 190, 74, 255));

            // Tempistiche V-Slice: conteggio percentuale (0.80s..1.95s) -> flash/conferma (1.95s) -> reveal rank + musica (2.25s)
            float pctRawT = std::max(0.0f, std::min(1.0f, (tSec - 0.80f) / 1.15f));
            float pctEase = 1.0f - (1.0f - pctRawT) * (1.0f - pctRawT) * (1.0f - pctRawT);
            int dispPct = (tSec >= 0.80f) ? (int)std::round(resultsUI.finalPct * pctEase) : 0;

            if (tSec >= 0.80f && tSec < 1.95f) {
                if (dispPct != resultsUI.lastTickPct && (uiTimer - resultsUI.lastTickMs) >= 48.0f) {
                    mixer.playSfx(sfx_scroll);
                    resultsUI.lastTickPct = dispPct;
                    resultsUI.lastTickMs = uiTimer;
                }
            }
            if (tSec >= 1.95f && !resultsUI.pctConfirmed) {
                resultsUI.pctConfirmed = true;
                mixer.playSfx(sfx_confirm);
                if (hasResultsEntrySfx) mixer.playSfx(sfx_resultsEntry);
            }
            bool rankRevealed = (tSec >= 2.25f);
            if (rankRevealed && !resultsUI.rankRevealTriggered) {
                resultsUI.rankRevealTriggered = true;
                if (fileExists(resultsUI.rankVoiceSfxPath)) mixer.playSfx(sfx_rankVoice);
                std::string introP = resultsUI.getIntroMusicPath(getAssetRoot());
                if (!introP.empty()) {
                    mixer.playBgm(introP.c_str(), false);
                    resultsUI.introMusicActive = true;
                    resultsUI.introMusicTimerSec = 0.0f;
                    double dur = mixer.bgm.loaded ? ov_time_total(&mixer.bgm.vf, -1) : 0.0;
                    resultsUI.introMusicDurSec = (dur > 0.1) ? (float)dur : 2.0f;
                } else {
                    mixer.playBgm(resultsUI.getMusicPath(getAssetRoot()).c_str(), true);
                }
            }
            if (resultsUI.introMusicActive) {
                resultsUI.introMusicTimerSec += dtMs / 1000.0f;
                if (resultsUI.introMusicTimerSec >= resultsUI.introMusicDurSec - 0.04f) {
                    resultsUI.introMusicActive = false;
                    mixer.playBgm(resultsUI.getMusicPath(getAssetRoot()).c_str(), true);
                }
            }

            if (rankRevealed && resultsUI.tex_rankScroll) {
                int rw = vita2d_texture_get_width(resultsUI.tex_rankScroll);
                int rh = vita2d_texture_get_height(resultsUI.tex_rankScroll);
                float rSc = 0.62f;
                float stepX = std::max(60.0f, rw * rSc + 16.0f);
                float stepY = std::max(46.0f, rh * rSc + 12.0f);
                for (int row = -1; row < 11; row++) {
                    float dir = (row % 2 == 0) ? 1.0f : -1.0f;
                    float shift = std::fmod(uiTimer * 0.045f * dir, stepX);
                    if (shift > 0.0f) shift -= stepX;
                    for (float x = shift - stepX; x < 1050.0f; x += stepX) {
                        vita2d_draw_texture_tint_scale(
                            resultsUI.tex_rankScroll, x, row * stepY + 40.0f, rSc, rSc, RGBA8(255, 255, 255, 165)
                        );
                    }
                }
            }

            // 2. Animazione personaggio dedicata al Rank (posizioni fedeli allo screenshot originale)
            if (rankRevealed) {
                float charTimeMs = (tSec - 2.25f) * 1000.0f;
                float secTimeMs = charTimeMs - resultsUI.secondaryDelaySec * 1000.0f;
                if (!resultsUI.at_charSecondary.anims.empty()) {
                    if (resultsUI.rankName == "PERFECT" && !resultsUI.isPico) {
                        ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charPrimary,   charTimeMs, 690.0f, 548.0f, 620.0f, 480.0f, resultsUI.primaryLoopFrame, 14.0f);
                        ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charSecondary, secTimeMs,  690.0f, 415.0f, 450.0f, 330.0f, resultsUI.secondaryLoopFrame, 14.0f);
                    } else if (resultsUI.rankName == "GREAT" && !resultsUI.isPico) {
                        // In GREAT: GF e' dietro a sinistra, BF e' grande in primo piano a destra
                        ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charSecondary, secTimeMs,  535.0f, 525.0f, 355.0f, 370.0f, resultsUI.secondaryLoopFrame, 14.0f);
                        ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charPrimary,   charTimeMs, 720.0f, 505.0f, 470.0f, 465.0f, resultsUI.primaryLoopFrame, 14.0f);
                    } else {
                        // In GOOD: GF dietro a destra, BF davanti a centro-destra
                        ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charSecondary, secTimeMs,  755.0f, 530.0f, 420.0f, 430.0f, resultsUI.secondaryLoopFrame, 14.0f);
                        ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charPrimary,   charTimeMs, 625.0f, 545.0f, 455.0f, 450.0f, resultsUI.primaryLoopFrame, 14.0f);
                    }
                } else {
                    ResultsScreenAssets::drawIntroLoopAtlas(resultsUI.at_charPrimary, charTimeMs, 695.0f, 552.0f, 660.0f, 520.0f, resultsUI.primaryLoopFrame, 14.0f);
                }
            }

            // 3. Scritta verticale del Rank scorrevole sul bordo destro (sotto alla barra nera superiore)
            if (rankRevealed && resultsUI.tex_rankText) {
                int tw = vita2d_texture_get_width(resultsUI.tex_rankText);
                int th = vita2d_texture_get_height(resultsUI.tex_rankText);
                float tSc = 0.64f;
                float stepY = std::max(72.0f, th * tSc + 12.0f);
                float shiftY = std::fmod(uiTimer * 0.08f, stepY);
                for (float y = -stepY + shiftY; y < 600.0f; y += stepY) {
                    vita2d_draw_texture_scale(resultsUI.tex_rankText, 954.0f - tw * tSc, y, tSc, tSc);
                }
            }

            // 4. Sound System (casse nere con sottile margine giallo a sinistra e base allineata allo SCORE)
            if (!resultsUI.at_soundSystem.anims.empty()) {
                int sf = (int)(tSec * 24.0f);
                ResultsScreenAssets::drawAnchored(resultsUI.at_soundSystem, resultsUI.at_soundSystem.anims.begin()->first, sf, 28.0f, 98.0f, 1.12f, false);
            }

            // 5. Barra nera superiore (topBarBlack) + RESULTS! ancorato a sinistra + Difficolta' + Titolo
            float barT = std::min(1.0f, tSec / 0.35f);
            float barEase = 1.0f - (1.0f - barT) * (1.0f - barT);
            float barY = -120.0f * (1.0f - barEase);
            if (resultsUI.tex_topBar) {
                int bw = vita2d_texture_get_width(resultsUI.tex_topBar);
                float bSc = 960.0f / std::max(1.0f, (float)bw);
                vita2d_draw_texture_scale(resultsUI.tex_topBar, 0.0f, barY, bSc, bSc);
            } else {
                vita2d_draw_rectangle(0, barY, 960, 92, RGBA8(10, 10, 16, 245));
            }
            if (!resultsUI.at_resultsTitle.anims.empty()) {
                int rf = (int)(tSec * 24.0f);
                ResultsScreenAssets::drawAnchored(resultsUI.at_resultsTitle, resultsUI.at_resultsTitle.anims.begin()->first, rf, 14.0f, barY + 8.0f, 0.60f, false);
            }
            if (tSec >= 0.45f) {
                float headSlide = std::min(1.0f, (tSec - 0.45f) / 0.35f);
                float hx = 330.0f + (1.0f - headSlide) * 140.0f;
                if (resultsUI.tex_diff) {
                    int dw = vita2d_texture_get_width(resultsUI.tex_diff);
                    int dh = vita2d_texture_get_height(resultsUI.tex_diff);
                    float dSc = std::min(108.0f / std::max(1.0f, (float)dw), 30.0f / std::max(1.0f, (float)dh));
                    vita2d_draw_texture_scale(resultsUI.tex_diff, hx, barY + 24.0f, dSc, dSc);
                }
                std::string songDisp = chart.songName;
                if (selectedSong >= 0 && selectedSong < (int)songs.size() && !songs[selectedSong].artist.empty()) {
                    songDisp += " by " + songs[selectedSong].artist;
                }
                vita2d_enable_clipping();
                vita2d_set_clip_rectangle((int)(hx + 116.0f), (int)std::max(0.0f, barY), 765, (int)(barY + 86.0f));
                if (pixelFont) vita2d_font_draw_text(pixelFont, hx + 118.0f, barY + 46.0f, RGBA8(255, 255, 255, 255), 16, songDisp.c_str());
                else vita2d_pgf_draw_text(font, hx + 118.0f, barY + 46.0f, RGBA8(255, 255, 255, 255), 0.92f, songDisp.c_str());
                vita2d_disable_clipping();
            }

            // 6. Colonna sinistra: ratingsPopin + 7 contatori animati con colori ufficiali V-Slice
            if (tSec >= 0.55f) {
                float rTime = tSec - 0.55f;
                if (!resultsUI.at_ratingsPopin.anims.empty()) {
                    resultsUI.at_ratingsPopin.drawFrame(resultsUI.at_ratingsPopin.anims.begin()->first, (int)(rTime * 24.0f), -68.0f, 104.0f, 0.68f, 0.68f, false, false);
                }
                if (tSec >= 0.85f) {
                    float cntT = std::min(1.0f, (tSec - 0.85f) / 0.95f);
                    auto lerpVal = [&](int target) -> int { return (int)std::round(target * cntT); };
                    resultsUI.drawTallieNumber(lerpVal(resultsUI.totalNotes), 294.0f, 120.0f, 0.66f, RGBA8(255, 255, 255, 255));
                    resultsUI.drawTallieNumber(lerpVal(maxCombo),             294.0f, 158.0f, 0.66f, RGBA8(255, 255, 255, 255));
                    resultsUI.drawTallieNumber(lerpVal(sickCount),            196.0f, 208.0f, 0.66f, RGBA8(137, 229, 158, 255));
                    resultsUI.drawTallieNumber(lerpVal(goodCount),            184.0f, 246.0f, 0.66f, RGBA8(137, 201, 229, 255));
                    resultsUI.drawTallieNumber(lerpVal(badCount),             168.0f, 284.0f, 0.66f, RGBA8(230, 207, 138, 255));
                    resultsUI.drawTallieNumber(lerpVal(shitCount),            186.0f, 322.0f, 0.66f, RGBA8(230, 140, 138, 255));
                    resultsUI.drawTallieNumber(lerpVal(misses),               220.0f, 360.0f, 0.66f, RGBA8(198, 138, 230, 255));
                }
            }

            // 7. Score Popin + badge NEW HIGHSCORE + 10 cifre digitali grandi (56 px) dentro la base delle casse
            if (tSec >= 1.15f) {
                float sTime = tSec - 1.15f;
                if (!resultsUI.at_scorePopin.anims.empty()) {
                    resultsUI.at_scorePopin.drawFrame(resultsUI.at_scorePopin.anims.begin()->first, (int)(sTime * 24.0f), -98.0f, 382.0f, 0.68f, 0.68f, false, false);
                }
                float scT = std::min(1.0f, sTime / 0.90f);
                int dispScore = (int)std::round(score * scT);
                resultsUI.drawDigitalScore(dispScore, 152.0f, 460.0f, 52.0f);

                if (resultsUI.newHighscore && tSec >= 2.0f && !resultsUI.at_highscoreNew.anims.empty()) {
                    int hf = (int)((tSec - 2.0f) * 24.0f);
                    ResultsScreenAssets::drawAnchored(resultsUI.at_highscoreNew, resultsUI.at_highscoreNew.anims.begin()->first, hf, 248.0f, 424.0f, 0.56f, true);
                }
            }

            // 8. Percentuale CLEAR: animazione grande a destra (0.80s..2.85s) con pop + flash alla conferma, poi compatta nella barra superiore
            if (tSec >= 0.80f) {
                if (tSec < 2.85f) {
                    float popSc = 0.74f;
                    if (tSec >= 1.95f && tSec < 2.25f) {
                        float k = (tSec - 1.95f) / 0.30f;
                        popSc = 0.74f + 0.16f * std::sin(k * 3.14159f);
                    }
                    float fadeOutY = (tSec > 2.55f) ? ((tSec - 2.55f) / 0.30f) * -65.0f : 0.0f;
                    float px = 590.0f, py = 185.0f + fadeOutY;
                    if (resultsUI.tex_clearText) vita2d_draw_texture_scale(resultsUI.tex_clearText, px, py, popSc, popSc);
                    std::string ps = std::to_string(dispPct);
                    float nx = px + 36.0f;
                    for (size_t i = 0; i < ps.size(); i++) {
                        std::string np = std::string("number ") + ps[i] + " ";
                        if (i == 0 && !resultsUI.at_clearNumL.anims.empty()) {
                            const SubTexture *st = resultsUI.at_clearNumL.getFrame(np, 0, false);
                            resultsUI.at_clearNumL.drawFrame(np, 0, nx + (st ? st->frameX * popSc : 0.0f), py + 48.0f + (st ? st->frameY * popSc : 0.0f), popSc, popSc, false, false);
                            nx += st ? (st->w + 4.0f) * popSc : 44.0f;
                        } else if (!resultsUI.at_clearNumR.anims.empty()) {
                            const SubTexture *st = resultsUI.at_clearNumR.getFrame(np, 0, false);
                            resultsUI.at_clearNumR.drawFrame(np, 0, nx + (st ? st->frameX * popSc : 0.0f), py + 48.0f + (st ? st->frameY * popSc : 0.0f), popSc, popSc, false, false);
                            nx += st ? (st->w + 4.0f) * popSc : 44.0f;
                        }
                    }
                    // Flash bianco breve al momento del reveal (1.95s..2.18s)
                    if (tSec >= 1.95f && tSec < 2.18f) {
                        int fa = (int)((1.0f - (tSec - 1.95f) / 0.23f) * 145.0f);
                        vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(255, 255, 255, std::max(0, std::min(255, fa))));
                    }
                } else {
                    float cx = 776.0f, cy = barY + 22.0f;
                    std::string ps = std::to_string(resultsUI.finalPct);
                    float nx = cx;
                    for (char c : ps) {
                        std::string np = std::string("number ") + c + " ";
                        const SubTexture *nst = resultsUI.at_clearNumSmall.getFrame(np, 0, false);
                        float nSc = 0.68f;
                        if (nst) {
                            resultsUI.at_clearNumSmall.drawFrame(np, 0, nx + nst->frameX * nSc, cy + (44.0f - (float)nst->h) * nSc + nst->frameY * nSc, nSc, nSc, false, false);
                            nx += (nst->w + 2.0f) * nSc;
                        } else {
                            nx += 20.0f;
                        }
                    }
                    if (resultsUI.tex_clearTextSmall) {
                        vita2d_draw_texture_scale(resultsUI.tex_clearTextSmall, nx + 2.0f, cy + 4.0f, 0.68f, 0.68f);
                    }
                }
            }

            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        // ==========================================
        // 8. GAMEPLAY (Proiezione V-Slice pura + Sincronia ov_time_tell)
        // ==========================================
        bool touchNow = (touch.reportNum > 0);
        bool touchJustTap = (touchNow && !prevTouchDown);
        prevTouchDown = touchNow;
        bool pauseBtnTapped = false;
        if (touchJustTap) {
            float tx = (float)touch.report[0].x * 960.0f / 1920.0f;
            float ty = (float)touch.report[0].y * 544.0f / 1088.0f;
            if (tx >= 875.0f && ty <= 82.0f) pauseBtnTapped = true;
        }

        if (!isPaused && ((justBtn & SCE_CTRL_START) || pauseBtnTapped)) {
            isPaused = true;
            pauseSelection = 0;
            SDL_LockAudio();
            mixer.song_playing = false;
            SDL_UnlockAudio();
            mixer.playSfx(sfx_scroll);
        }

        if (isPaused) {
            const char *pauseItems[5] = {
                "RESUME",
                "RESTART SONG",
                "CHANGE DIFFICULTY",
                practiceMode ? "DISABLE PRACTICE MODE" : "ENABLE PRACTICE MODE",
                "EXIT TO MENU"
            };
            if (justBtn & SCE_CTRL_UP) {
                pauseSelection = (pauseSelection + 4) % 5;
                mixer.playSfx(sfx_scroll);
            }
            if (justBtn & SCE_CTRL_DOWN) {
                pauseSelection = (pauseSelection + 1) % 5;
                mixer.playSfx(sfx_scroll);
            }
            bool confirmPause = (justBtn & (SCE_CTRL_CROSS | SCE_CTRL_START)) != 0;
            if (touchJustTap) {
                float ty = (float)touch.report[0].y * 544.0f / 1088.0f;
                int hitIdx = (int)((ty - 125.0f) / 68.0f);
                if (hitIdx >= 0 && hitIdx < 5) {
                    pauseSelection = hitIdx;
                    confirmPause = true;
                }
            }
            if (justBtn & SCE_CTRL_CIRCLE) {
                pauseSelection = 0;
                confirmPause = true;
            }
            if (confirmPause) {
                mixer.playSfx(sfx_confirm);
                if (pauseSelection == 0) {
                    isPaused = false;
                    if (songStarted) {
                        SDL_LockAudio();
                        mixer.song_playing = mixer.inst.loaded;
                        SDL_UnlockAudio();
                    }
                } else if (pauseSelection == 1) {
                    isPaused = false;
                    prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                    continue;
                } else if (pauseSelection == 2) {
                    selectedDiff = (selectedDiff + 1) % 3;
                    isPaused = false;
                    prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                    continue;
                } else if (pauseSelection == 3) {
                    practiceMode = !practiceMode;
                } else if (pauseSelection == 4) {
                    isPaused = false;
                    mixer.stopAll();
                    mixer.playSfx(sfx_cancel);
                    mixer.playBgm(getMenuMusicPath().c_str(), true);
                    uiTimer = 0.0f;
                    state = isStoryPlaylist ? GameState::STORY_MENU : GameState::FREEPLAY_MENU;
                    continue;
                }
            }

            vita2d_wait_rendering_done();
            vita2d_start_drawing();
            vita2d_clear_screen();
            curStage.drawLayerRange(-10000, curStage.def.gfZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
            drawAbotUnderNene();
        charGF.drawVSlice(curStage.def.gfX, curStage.def.gfY + (charGF.def.id.find("nene") == 0 ? 58.0f : 0.0f), camFocusX, camFocusY, camZoom, false);
            curStage.drawLayerRange(curStage.def.gfZ, curStage.def.dadZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
            if (!opponentIsGf) charDad.drawVSlice(curStage.def.dadX, curStage.def.dadY, camFocusX, camFocusY, camZoom, false);
            curStage.drawLayerRange(curStage.def.dadZ, curStage.def.bfZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
            charBF.drawVSlice(curStage.def.bfX, curStage.def.bfY, camFocusX, camFocusY, camZoom, true);
            curStage.drawLayerRange(curStage.def.bfZ, 10000, camFocusX, camFocusY, camZoom, stageAnimTimer);

            vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 175));
            for (int i = 0; i < 5; i++) {
                float py = 135.0f + i * 68.0f;
                float px = (i == pauseSelection) ? 75.0f : 55.0f;
                float sc = (i == pauseSelection) ? 0.68f : 0.56f;
                if (i == pauseSelection) vita2d_draw_rectangle(0, py - 6, 540, 52, RGBA8(255, 255, 255, 28));
                alphabet.drawText(pauseItems[i], px, py, sc, stageAnimTimer);
            }
            const char *diffDisp[3] = {"Easy", "Normal", "Hard"};
            vita2d_pgf_draw_textf(font, 650, 425, RGBA8(255, 255, 255, 255), 1.0f, "%s", chart.songName.c_str());
            vita2d_pgf_draw_textf(font, 650, 452, RGBA8(220, 220, 235, 255), 0.9f, "Artist: %s", songs[selectedSong].artist.c_str());
            vita2d_pgf_draw_textf(font, 650, 479, RGBA8(220, 220, 235, 255), 0.9f, "Difficulty: %s", diffDisp[selectedDiff]);
            vita2d_pgf_draw_textf(font, 650, 506, RGBA8(255, 190, 190, 255), 0.9f, "%d Blue Balls", blueBallsCount);

            vita2d_end_drawing();
            vita2d_swap_buffers();
            sceDisplayWaitVblankStart();
            continue;
        }

        stageAnimTimer += dtMs;
        float beatMs = 60000.0f / chart.bpm;
        float songPosition = 0.0f;

        if (!songStarted) {
            countdownTimer += dtMs;
            songPosition = countdownTimer;

            int step = (int)((countdownTimer + 4.0f * beatMs) / beatMs);
            if (step > countdownStep && countdownStep < 4) {
                if (countdownStep >= 0 && countdownStep < 4) mixer.playSfx(sfx_intro[countdownStep]);
                countdownStep++;
            }

            if (countdownTimer >= 0.0f) {
                songStarted = true;
                SDL_LockAudio();
                mixer.song_playing = mixer.inst.loaded;
                SDL_UnlockAudio();
            }
        } else {
            SDL_LockAudio();
            if (mixer.inst.loaded) {
                double sec = ov_time_tell(&mixer.inst.vf);
                songPosition = (float)(sec * 1000.0);
            } else {
                songPosition = (float)((double)mixer.song_frames_played * 1000.0 / 44100.0);
            }
            bool isPlaying = mixer.song_playing;
            SDL_UnlockAudio();

            if (!isPlaying && songPosition > 2000.0f) {
                uiTimer = 0.0f;
                if (selectedWeek >= 0 && selectedWeek < (int)weeks.size()) {
                    if (score > weekHighScores[weeks[selectedWeek].id]) weekHighScores[weeks[selectedWeek].id] = score;
                }
                int totalPlayerN = 0;
                for (const auto &cn : chart.notes) if (cn.isPlayer) totalPlayerN++;
                totalPlayerN = std::max(1, totalPlayerN);
                int hitGood = sickCount + goodCount;
                int finalPct = std::max(0, std::min(100, (int)std::round(100.0f * (float)hitGood / (float)totalPlayerN)));
                if (misses == 0 && badCount == 0 && shitCount == 0 && hitGood > 0) finalPct = 100;
                bool gotNewHS = false;
                if (selectedSong >= 0 && selectedSong < (int)songs.size()) {
                    std::string sk = songs[selectedSong].id + "_" + diffKeys[selectedDiff];
                    if (score > songHighScores[sk] && score > 0) {
                        songHighScores[sk] = score;
                        gotNewHS = true;
                    }
                    if (finalPct > songClearPct[sk]) songClearPct[sk] = finalPct;
                }
                if (isStoryPlaylist) {
                    storyTotalScore  += score;
                    storyTotalSick   += sickCount;
                    storyTotalGood   += goodCount;
                    storyTotalBad    += badCount;
                    storyTotalShit   += shitCount;
                    storyTotalMisses += misses;
                    storyTotalNotes  += totalPlayerN;
                    if (maxCombo > storyMaxCombo) storyMaxCombo = maxCombo;

                    if (storyQueueIdx + 1 < (int)storyQueue.size()) {
                        storyQueueIdx++;
                        for (int i = 0; i < (int)songs.size(); i++) {
                            if (songs[i].id == storyQueue[storyQueueIdx]) { selectedSong = i; break; }
                        }
                        prepareSong(songs[selectedSong], diffKeys[selectedDiff]);
                        continue;
                    } else {
                        // Ultima canzone della week: mostra i totali cumulativi nella schermata risultati
                        score        = storyTotalScore;
                        sickCount    = storyTotalSick;
                        goodCount    = storyTotalGood;
                        badCount     = storyTotalBad;
                        shitCount    = storyTotalShit;
                        misses       = storyTotalMisses;
                        totalPlayerN = storyTotalNotes;
                        maxCombo     = storyMaxCombo;
                        int totalHit = sickCount + goodCount + badCount + shitCount;
                        finalPct = (totalPlayerN > 0) ? std::max(0, std::min(100, (int)std::round((totalHit * 100.0f) / (float)totalPlayerN))) : 100;
                    }
                }
                mixer.stopAll();
                {
                    std::string earlyRankIn = getAssetRoot() + "/sounds/ranks/" +
                        (finalPct < 60 ? "rankinbad.ogg" : (finalPct >= 100 ? "rankinperfect.ogg" : "rankinnormal.ogg"));
                    if (fileExists(earlyRankIn)) {
                        sfx_rankIn.loadOgg(earlyRankIn.c_str());
                        mixer.playSfx(sfx_rankIn);
                    } else if (hasResultsEntrySfx) {
                        mixer.playSfx(sfx_resultsEntry);
                    } else {
                        mixer.playSfx(sfx_confirm);
                    }
                }
                std::string curPlayerId = (selectedSong >= 0 && selectedSong < (int)songs.size()) ? songs[selectedSong].player : "bf";
                vita2d_wait_rendering_done();
                curStage.unload();
                charBF.unload();
                charDad.unload();
                charGF.unload();
                if (isSserafimStage) {
                    charYunjin.unload();
                    charChaewon.unload();
                    charEunchae.unload();
                }
                resultsUI.load(getAssetRoot(), diffKeys[selectedDiff], curPlayerId, finalPct, totalPlayerN, gotNewHS);
                if (fileExists(resultsUI.rankVoiceSfxPath)) sfx_rankVoice.loadOgg(resultsUI.rankVoiceSfxPath.c_str());
                resultsUI.introMusicActive = false;
                resultsUI.introMusicTimerSec = 0.0f;
                resultsUI.introMusicDurSec = 0.0f;
                uiTimer = 0.0f;
                state = GameState::RESULTS;
                continue;
            }
        }

        int curBeat = (int)std::floor(songPosition / beatMs);
        if (curBeat > lastBeat) {
            lastBeat = curBeat;
            charBF.onBeat(false);
            charDad.onBeat(false);
            charGF.onBeat(true);
            if (isSserafimStage) {
                if (sserafimYunjinCanDance) charYunjin.onBeat(false);
                charChaewon.onBeat(false);
                charEunchae.onBeat(false);
                if (sserafimPulseEnabled && !sserafimPulseCols.empty()) {
                    size_t ci = (size_t)(curBeat % (int)sserafimPulseCols.size());
                    size_t di = (size_t)(curBeat % (int)std::max((size_t)1, sserafimPulseDurs.size()));
                    size_t ii = (size_t)(curBeat % (int)std::max((size_t)1, sserafimPulseInts.size()));
                    sserafimBackLightCol = sserafimPulseCols[ci];
                    sserafimBackLightAlpha = sserafimPulseInts.empty() ? 0.8f : sserafimPulseInts[ii] * 0.85f;
                    float dur = (sserafimPulseDurs.empty() || sserafimPulseDurs[di] <= 0.02f) ? 0.45f : sserafimPulseDurs[di];
                    sserafimBackLightSpeed = sserafimBackLightAlpha / dur;
                }
            }
            iconBeatScale = 1.22f;
            if (curBeat % 4 == 0) {
                camZoom += 0.025f;
                if (curStage.def.id.find("philly") != std::string::npos) {
                    phillyLightColorIdx = (phillyLightColorIdx + 1) % 5;
                    phillyLightAlpha = 1.0f;
                }
            }
            if (curStage.def.id.find("philly") != std::string::npos) {
                phillyTrainCooldown++;
                if (curBeat % 8 == 4 && !phillyTrainMoving && phillyTrainCooldown > 8) {
                    phillyTrainMoving = true;
                    phillyTrainX = 2000.0f;
                    phillyTrainCooldown = 0;
                    mixer.playSfx(sfx_train);
                    charGF.playAnim("hairBlow", 3200.0f, true, true);
                }
            }
        }

        if (charGF.def.id == "pico-speaker" && !chart.picoEvents.empty()) {
            static const char *picoShoots[4] = {"shoot1", "shoot2", "shoot3", "shoot4"};
            for (auto &pe : chart.picoEvents) {
                if (!pe.triggered && songPosition >= pe.time) {
                    pe.triggered = true;
                    int dir = pe.dir;
                    if (dir == 3) dir -= (rand() & 1);
                    else if (dir == 0) dir += (rand() & 1);
                    dir = std::max(0, std::min(3, dir));
                    charGF.playAnim(picoShoots[dir], 1200.0f, false, true);
                }
            }
        }

        for (auto &ev : chart.events) {
            if (!ev.triggered && songPosition >= ev.time) {
                ev.triggered = true;
                if (ev.type == "FocusCamera") {
                    if (ev.target == -1 && ev.hasCamCoords) {
                        targetCamFocusX = ev.camX;
                        targetCamFocusY = ev.camY;
                    } else {
                        setCameraTargetToChar(ev.target);
                        if (ev.hasCamCoords) {
                            targetCamFocusX += ev.camX;
                            targetCamFocusY += ev.camY;
                        }
                    }
                } else if (ev.type == "ZoomCamera") {
                    if (ev.val1 > 0.05f) {
                        targetCamZoom = (ev.mode == "direct") ? ev.val1 : (curStage.def.cameraZoom * ev.val1);
                    }
                } else if (ev.type == "PlayAnimation") {
                    std::string animName = ev.anim.empty() ? "hey" : ev.anim;
                    if (ev.str1 == "dad" || ev.str1 == "opponent") {
                        charDad.playAnim(animName, 700.0f, false, true);
                    } else if (ev.str1 == "gf" || ev.str1 == "girlfriend") {
                        charGF.playAnim(animName, 700.0f, false, true);
                    } else {
                        charBF.playAnim(animName, 700.0f, false, true);
                    }
                } else if (ev.type == "AddCamZoomPsych") {
                    float gz = (ev.val1 != 0.0f) ? ev.val1 : 0.015f;
                    camZoom += gz;
                } else if (ev.type == "ScrollSpeed") {
                    if (ev.val1 > 0.1f) chart.scrollSpeed = ev.val1;
                } else if (ev.type == "NoteSwapEvent") {
                    if (ev.str2.find("pixel") != std::string::npos) isPixelStage = true;
                    else if (!ev.str2.empty()) isPixelStage = false;
                } else if (ev.type == "ChangeCharacterCL" && !ev.str2.empty()) {
                    vita2d_wait_rendering_done();
                    std::string stDir = curStage.def.directory.empty() ? "shared" : curStage.def.directory;
                    if (ev.str1 == "bf" || ev.str1 == "boyfriend") {
                        charBF.load(ev.str2, stDir, "app0:/assets/images/BOYFRIEND");
                        if (charBF.atlas.tex && !charBF.def.isPixel) vita2d_texture_set_filters(charBF.atlas.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
                    } else if (ev.str1 == "gf" || ev.str1 == "girlfriend") {
                        charGF.load(ev.str2, stDir, "app0:/assets/images/GF_assets");
                        if (charGF.atlas.tex && !charGF.def.isPixel) vita2d_texture_set_filters(charGF.atlas.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
                    } else if (ev.str1 == "dad" || ev.str1 == "opponent") {
                        charDad.load(ev.str2, stDir, "app0:/assets/images/DADDY_DEAREST");
                        if (charDad.atlas.tex && !charDad.def.isPixel) vita2d_texture_set_filters(charDad.atlas.tex, SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
                    }
                } else if (isSserafimStage) {
                    if (ev.type == "sserafimShow" && ev.boolArr.size() >= 5) {
                        for (int k = 0; k < 5; k++) sserafimVis[k] = ev.boolArr[k];
                    } else if (ev.type == "sserafimSing" && ev.boolArr.size() >= 5) {
                        for (size_t k = 0; k < std::min((size_t)6, ev.boolArr.size()); k++) sserafimSing[k] = ev.boolArr[k];
                    } else if (ev.type == "sserafimKick") {
                        if (ev.flag) {
                            if (charYunjin.def.anims.count("kick2")) charYunjin.playAnim("kick2", 2550.0f, false, true);
                            mixer.playSfx(sfx_doorKick2);
                            sserafimVis[5] = true;
                            sserafimYunjinCanDance = true;
                            sserafimDoorRevealTimer = 23.0f / 24.0f;
                        } else {
                            if (charYunjin.def.anims.count("kick1")) charYunjin.playAnim("kick1", 99999.0f, false, true);
                            mixer.playSfx(sfx_doorKick1);
                        }
                    } else if (ev.type == "sserafimDark") {
                        sserafimDarkTarget = std::max(0.0f, std::min(0.85f, ev.val1));
                        float dur = std::max(0.05f, ev.val2);
                        sserafimDarkSpeed = std::abs(sserafimDarkTarget - sserafimDarkAmt) / dur;
                    } else if (ev.type == "sserafimLights") {
                        sserafimTruckLightAlpha = std::max(0.0f, std::min(1.0f, ev.val1));
                        sserafimTruckLightSpeed = sserafimTruckLightAlpha / std::max(0.05f, ev.val2);
                    } else if (ev.type == "sserafimPulseLights") {
                        sserafimPulseEnabled = ev.flag;
                        if (!ev.colorArr.empty()) sserafimPulseCols = ev.colorArr;
                        if (!ev.durArr.empty())   sserafimPulseDurs = ev.durArr;
                        if (!ev.intArr.empty())   sserafimPulseInts = ev.intArr;
                    } else if (ev.type == "sserafimFlash") {
                        sserafimFlashAlpha = 1.0f;
                        sserafimFlashSpeed = 1.0f / std::max(0.1f, ev.val2);
                    } else if (ev.type == "sserafimCover") {
                        sserafimCoverVis = ev.flag;
                    }
                }
            }
        }

        float lerpFactor = std::min(1.0f, dtMs * 0.0045f);
        camFocusX += (targetCamFocusX - camFocusX) * lerpFactor;
        camFocusY += (targetCamFocusY - camFocusY) * lerpFactor;
        camZoom   += (targetCamZoom - camZoom) * (dtMs * 0.007f);
        iconBeatScale += (1.0f - iconBeatScale) * (dtMs * 0.012f);

        for (size_t i = 0; i < popups.size(); ) {
            popups[i].y += popups[i].vy * (dtMs / 1000.0f);
            popups[i].vy += 980.0f * (dtMs / 1000.0f);
            popups[i].alpha -= dtMs * 0.38f;
            if (popups[i].alpha <= 0.0f) popups.erase(popups.begin() + i);
            else i++;
        }

        float oppStrumX = 28.0f, oppStrumY = 24.0f, oppSpacing = 44.0f;
        float plrStrumX = 185.0f, plrStrumY = optDownscroll ? 432.0f : 38.0f, laneSpacing = 170.0f;
        bool pressed[4] = {false, false, false, false};
        for (int lane = 0; lane < 4; lane++) {
            if (isBindPressed(optBindPrimary[lane], pad, backTouch) ||
                isBindPressed(optBindSecondary[lane], pad, backTouch)) {
                pressed[lane] = true;
            }
        }

        const float arrowCenterOffset = 45.0f;
        const float touchZoneStartX = plrStrumX + arrowCenterOffset - laneSpacing * 0.5f;
        const float touchZoneEndX   = touchZoneStartX + 4.0f * laneSpacing;
        for (int i = 0; i < (int)touch.reportNum; i++) {
            float tx = (float)touch.report[i].x * 960.0f / 1920.0f;
            float ty = (float)touch.report[i].y * 544.0f / 1088.0f;
            if (tx >= 875.0f && ty <= 82.0f) continue; // pulsante pausa
            if (tx >= touchZoneStartX && tx < touchZoneEndX) {
                int lane = (int)((tx - touchZoneStartX) / laneSpacing);
                if (lane >= 0 && lane < 4) pressed[lane] = true;
            }
        }
        if (optRearTouch) {
            for (int i = 0; i < (int)backTouch.reportNum; i++) {
                float bx = (float)backTouch.report[i].x * 960.0f / 1920.0f;
                int lane = (int)(bx / 240.0f);
                if (lane >= 0 && lane < 4) pressed[lane] = true;
            }
        }

        bool justPressed[4];
        for (int i = 0; i < 4; i++) {
            justPressed[i] = (pressed[i] && !old_pressed[i]);
            old_pressed[i] = pressed[i];
            if (laneConfirmTimer[i] > 0.0f) laneConfirmTimer[i] -= dtMs;
            if (oppConfirmTimer[i]  > 0.0f) oppConfirmTimer[i]  -= dtMs;
        }

        auto isHazardNote = [](const std::string &kind) -> bool {
            return (kind == "markov" || kind == "markovBE" || kind == "markovBlood" ||
                    kind == "Hurt Note" || kind == "hurt");
        };

        for (int lane = 0; lane < 4; lane++) {
            if (justPressed[lane]) {
                bool matched = false;
                for (auto &n : chart.notes) {
                    if (n.isPlayer && !n.hit && !n.missed && n.lane == lane) {
                        float diff = std::fabs((n.time + (float)optAudioOffset) - songPosition);
                        if (diff <= 160.0f) {
                            n.hit = true;
                            n.holding = (n.length > 0.0f);
                            matched = true;
                            if (isHazardNote(n.kind)) {
                                combo = 0;
                                misses++;
                                if (n.kind == "markov") health = 0.0f;
                                else health = std::max(0.0f, health - 0.45f);
                                charBF.playAnim(bfMissStates[lane], 450.0f, false, true);
                                mixer.playSfx(sfx_miss[0]);
                                break;
                            }
                            combo++;
                            maxCombo = std::max(maxCombo, combo);
                            mixer.voices_bf.mute = false;
                            if (n.kind == "noanim" || n.kind == "noanimation") {
                                // Nessuna animazione di canto
                            } else if (n.kind == "GF Sing" || n.kind == "gf") {
                                charGF.playAnim(bfSingStates[lane], 450.0f, false, true);
                            } else if (n.kind.find("weekend-1-") == 0) {
                                blazinPunchToggle = 1 - blazinPunchToggle;
                                std::string pk = n.kind.substr(10);
                                std::string pAnim = "idle", oAnim = "";
                                if (pk == "punchhigh") { pAnim = blazinPunchToggle ? "punchHigh1" : "punchHigh2"; oAnim = "hitHigh"; }
                                else if (pk == "punchhighblocked") { pAnim = blazinPunchToggle ? "punchHigh1" : "punchHigh2"; oAnim = "block"; }
                                else if (pk == "punchhighspin") { pAnim = blazinPunchToggle ? "punchHigh1" : "punchHigh2"; oAnim = "hitSpin"; }
                                else if (pk == "punchlow") { pAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; oAnim = "hitLow"; }
                                else if (pk == "punchlowblocked") { pAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; oAnim = "block"; }
                                else if (pk == "punchlowdodged") { pAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; oAnim = "dodge"; }
                                else if (pk == "punchlowspin") { pAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; oAnim = "hitSpin"; }
                                else if (pk == "blockhigh") { pAnim = "block"; oAnim = blazinPunchToggle ? "punchHigh1" : "punchHigh2"; }
                                else if (pk == "blocklow") { pAnim = "block"; oAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; }
                                else if (pk == "blockspin") { pAnim = "block"; oAnim = "hitSpin"; }
                                else if (pk == "dodgehigh") { pAnim = "dodge"; oAnim = blazinPunchToggle ? "punchHigh1" : "punchHigh2"; }
                                else if (pk == "dodgelow") { pAnim = "dodge"; oAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; }
                                else if (pk == "fakeout") { pAnim = "fakeout"; oAnim = "cringe"; }
                                else if (pk == "taunt") { pAnim = "taunt"; oAnim = "pissed"; }
                                else if (pk == "hithigh") { pAnim = "hitHigh"; oAnim = blazinPunchToggle ? "punchHigh1" : "punchHigh2"; }
                                else if (pk == "hitlow") { pAnim = "hitLow"; oAnim = blazinPunchToggle ? "punchLow1" : "punchLow2"; }
                                else if (pk == "picouppercutprep") { pAnim = "uppercutPrep"; }
                                else if (pk == "picouppercut") { pAnim = "uppercut"; oAnim = "uppercutHit"; }
                                charBF.playAnim(pAnim, 650.0f, false, true);
                                if (!oAnim.empty() && !opponentIsGf) charDad.playAnim(oAnim, 650.0f, false, true);
                            } else if (isSserafimStage) {
                                if (sserafimSing[0] && sserafimVis[0]) charYunjin.playAnim(bfSingStates[lane], 450.0f, false, true);
                                if (sserafimSing[1] && sserafimVis[1]) charDad.playAnim(bfSingStates[lane], 450.0f, false, true);
                                if (sserafimSing[2] && sserafimVis[2]) charChaewon.playAnim(bfSingStates[lane], 450.0f, false, true);
                                if (sserafimSing[3] && sserafimVis[3]) charEunchae.playAnim(bfSingStates[lane], 450.0f, false, true);
                                if (sserafimVis[4]) {
                                    if (n.kind == "sakura-bf1") charBF.playAnim(std::string(bfSingStates[lane]) + "-bf1", 450.0f, false, true);
                                    else if (n.kind == "sakura-bf2") charBF.playAnim(std::string(bfSingStates[lane]) + "-bf2", 450.0f, false, true);
                                    else if (n.kind == "sakura-joint") charBF.playAnim(std::string(bfSingStates[lane]) + "-joint", 450.0f, false, true);
                                    else if (sserafimSing[4]) charBF.playAnim(bfSingStates[lane], 450.0f, false, true);
                                }
                                if (sserafimSing[5] && sserafimVis[5]) charGF.playAnim(bfSingStates[lane], 450.0f, false, true);
                            } else {
                                charBF.playAnim(bfSingStates[lane], 450.0f, false, true);
                                if (charGF.def.id == "pico-speaker" && chart.picoEvents.empty()) {
                                    static const char *picoShoots[4] = {"shoot1", "shoot2", "shoot3", "shoot4"};
                                    charGF.playAnim(picoShoots[lane % 4], 1200.0f, false, true);
                                }
                            }
                            laneConfirmTimer[lane] = 150.0f;
                            health = std::min(2.0f, health + 0.045f);

                            int rType = 0;
                            if (diff <= 45.0f) { score += 350; rType = 0; sickCount++; }
                            else if (diff <= 90.0f) { score += 200; rType = 1; goodCount++; }
                            else if (diff <= 130.0f) { score += 100; rType = 2; badCount++; }
                            else { score += 50; rType = 3; shitCount++; }

                            popups.push_back({rType, combo, 420.0f, 195.0f, -240.0f, 255.0f});
                            break;
                        }
                    }
                }
                if (!optGhostTapping && !matched) {
                    combo = 0;
                    misses++;
                    health = std::max(0.0f, health - 0.045f);
                    score = std::max(0, score - 10);
                    charBF.playAnim(bfMissStates[lane], 450.0f, false, true);
                    mixer.playSfx(sfx_miss[0]);
                }
            }
        }

        for (auto &n : chart.notes) {
            if (!n.isPlayer) {
                if (!n.hit && songPosition >= n.time) {
                    n.hit = true;
                    n.holding = (n.length > 0.0f);
                    {
                        auto &oppChar = (opponentIsGf ? charGF : charDad);
                        if (n.kind == "noanim" || n.kind == "noanimation") {
                            // Nessuna animazione
                        } else if (n.kind == "GF Sing" || n.kind == "gf") {
                            charGF.playAnim(bfSingStates[n.lane], 450.0f, false, true);
                        } else if (n.kind == "ugh" && oppChar.def.anims.count("ugh")) {
                            oppChar.playAnim("ugh", 600.0f, false, true);
                        } else if (n.kind.find("weekend-1-") == 0) {
                            std::string ok = n.kind.substr(10);
                            std::string oAnim = "idle";
                            if (ok == "darnelluppercutprep") oAnim = "uppercutPrep";
                            else if (ok == "darnelluppercut") { oAnim = "uppercut"; charBF.playAnim("dodge", 650.0f, false, true); }
                            else if (ok == "hithigh") oAnim = "hitHigh";
                            else if (ok == "hitlow") oAnim = "hitLow";
                            else if (ok == "idle") oAnim = "idle";
                            oppChar.playAnim(oAnim, 650.0f, false, true);
                        } else {
                            std::string stName = bfSingStates[n.lane];
                            if (n.kind == "mom" || n.kind == "alt" || n.kind == "Alt Animation") {
                                std::string altName = stName + "-alt";
                                if (oppChar.def.anims.count(altName)) stName = altName;
                            }
                            oppChar.playAnim(stName, 450.0f, false, true);
                        }
                    }
                    oppConfirmTimer[n.lane] = 150.0f;
                }
                if (n.hit && n.holding) {
                    if (songPosition <= n.time + n.length) {
                        auto &oppChar = (opponentIsGf ? charGF : charDad);
                        std::string stName = bfSingStates[n.lane];
                        if (n.kind == "mom" || n.kind == "alt" || n.kind == "Alt Animation") {
                            std::string altName = stName + "-alt";
                            if (oppChar.def.anims.count(altName)) stName = altName;
                        }
                        oppChar.playAnim(stName, 200.0f, false, false);
                        oppConfirmTimer[n.lane] = 80.0f;
                    } else n.holding = false;
                }
            }

            if (n.isPlayer && n.hit && n.holding) {
                if (songPosition <= n.time + n.length) {
                    if (pressed[n.lane]) {
                        charBF.playAnim(bfSingStates[n.lane], 200.0f, false, false);
                        laneConfirmTimer[n.lane] = 80.0f;
                        health = std::min(2.0f, health + 0.00025f * dtMs);
                        holdScoreAccum += 0.15f * dtMs;
                        if (holdScoreAccum >= 1.0f) {
                            int add = (int)holdScoreAccum;
                            score += add; holdScoreAccum -= add;
                        }
                    } else if (songPosition > n.time + 120.0f) n.holding = false;
                } else n.holding = false;
            }

            if (n.isPlayer && !n.hit && !n.missed && (songPosition - n.time) > 160.0f) {
                n.missed = true;
                if (isHazardNote(n.kind)) continue; // Saltare note Markov / Hurt non conta come miss!
                misses++;
                combo = 0;
                score = std::max(0, score - 50);
                health -= 0.12f;
                mixer.voices_bf.mute = true;
                mixer.playSfx(sfx_miss[n.lane % 3]);
                if (n.kind.find("weekend-1-") == 0) {
                    std::string mk = n.kind.substr(10);
                    if (mk.find("low") != std::string::npos) {
                        charBF.playAnim("hitLow", 600.0f, false, true);
                        if (!opponentIsGf) charDad.playAnim("punchLow1", 600.0f, false, true);
                    } else {
                        charBF.playAnim("hitHigh", 600.0f, false, true);
                        if (!opponentIsGf) charDad.playAnim("punchHigh1", 600.0f, false, true);
                    }
                } else {
                    charBF.playAnim(bfMissStates[n.lane], 450.0f, false, true);
                }
            }
        }

        if (practiceMode && health < 0.1f) health = 0.1f;
        if (health <= 0.0f) {
            blueBallsCount++;
            mixer.stopAll();
            mixer.playSfx(sfx_loss);
            gameOverConfirmed = false;
            gameOverRetrying = false;
            gameOverTimer = 0.0f;
            gameOverRetryTimer = 0.0f;
            state = GameState::GAME_OVER;
            continue;
        }

        if (curStage.def.id.find("philly") != std::string::npos) {
            if (phillyLightAlpha > 0.0f) phillyLightAlpha = std::max(0.0f, phillyLightAlpha - dtMs * 0.00045f);
            if (phillyTrainMoving) {
                phillyTrainX -= dtMs * 2.8f;
                if (phillyTrainX < -4200.0f) {
                    phillyTrainMoving = false;
                    phillyTrainX = 2000.0f;
                    charGF.playAnim("hairLand", 450.0f, false, true);
                }
            }
            for (auto &pr : curStage.props) {
                if (pr.def.name == "train" || pr.def.assetPath.find("train") != std::string::npos) {
                    pr.def.posX = phillyTrainX;
                }
            }
        }

        charBF.update(dtMs);
        charDad.update(dtMs);
        charGF.update(dtMs);
        if (isSserafimStage) {
            charYunjin.update(dtMs);
            charChaewon.update(dtMs);
            charEunchae.update(dtMs);
            float dtS = dtMs / 1000.0f;
            if (sserafimDarkAmt < sserafimDarkTarget) sserafimDarkAmt = std::min(sserafimDarkTarget, sserafimDarkAmt + sserafimDarkSpeed * dtS);
            else if (sserafimDarkAmt > sserafimDarkTarget) sserafimDarkAmt = std::max(sserafimDarkTarget, sserafimDarkAmt - sserafimDarkSpeed * dtS);
            if (sserafimFlashAlpha > 0.0f) sserafimFlashAlpha = std::max(0.0f, sserafimFlashAlpha - sserafimFlashSpeed * dtS);
            if (sserafimTruckLightAlpha > 0.0f) sserafimTruckLightAlpha = std::max(0.0f, sserafimTruckLightAlpha - sserafimTruckLightSpeed * dtS);
            if (sserafimBackLightAlpha > 0.0f) sserafimBackLightAlpha = std::max(0.0f, sserafimBackLightAlpha - sserafimBackLightSpeed * dtS);
            if (sserafimDoorRevealTimer >= 0.0f) {
                sserafimDoorRevealTimer -= dtS;
                if (sserafimDoorRevealTimer <= 0.0f) {
                    if (auto *td = curStage.findPropByAsset("truck-door")) td->visible = true;
                    sserafimDoorRevealTimer = -1.0f;
                }
            }
            if (auto *tl1 = curStage.findPropByAsset("truck-light1")) tl1->alpha = sserafimTruckLightAlpha;
            if (auto *tl2 = curStage.findPropByAsset("truck-light2")) tl2->alpha = sserafimTruckLightAlpha;
            if (auto *blc = curStage.findPropByAsset("back-light-color")) { blc->alpha = sserafimBackLightAlpha; blc->tint = sserafimBackLightCol; }
            if (auto *blw = curStage.findPropByAsset("back-light-white")) blw->alpha = sserafimBackLightAlpha * 0.8f;
        }

        vita2d_wait_rendering_done();
        vita2d_start_drawing();
        vita2d_clear_screen();

        // Rendering ordinato per zIndex fedele al motore V-Slice:
        // 1. Prop dietro a GF (zIndex < gfZ)
        curStage.drawLayerRange(-10000, curStage.def.gfZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
        // 2. GF
        if (isSserafimStage && sserafimDarkAmt > 0.01f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (int)(sserafimDarkAmt * 210.0f)));
        drawAbotUnderNene();
        if (!isSserafimStage || sserafimVis[5]) charGF.drawVSlice(curStage.def.gfX, curStage.def.gfY + (charGF.def.id.find("nene") == 0 ? 112.0f : (charGF.def.id == "sserafim-gf" ? 105.0f : 0.0f)), camFocusX, camFocusY, camZoom, false);
        // 3. Prop tra GF e Dad (es. limousine in Week 4 che ha zIndex 150!)
        curStage.drawLayerRange(curStage.def.gfZ, curStage.def.dadZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
        // 4. Dad (Opponent)
        if (!opponentIsGf && (!isSserafimStage || sserafimVis[1])) charDad.drawVSlice(curStage.def.dadX, curStage.def.dadY, camFocusX, camFocusY, camZoom, false);
        // 5. Prop tra Dad e BF
        curStage.drawLayerRange(curStage.def.dadZ, curStage.def.bfZ, camFocusX, camFocusY, camZoom, stageAnimTimer);
        // 6. Boyfriend (Player)
        if (!isSserafimStage || sserafimVis[4]) charBF.drawVSlice(curStage.def.bfX, curStage.def.bfY, camFocusX, camFocusY, camZoom, true);
        if (isSserafimStage) {
            if (sserafimVis[0]) charYunjin.drawVSlice(-525.7f, 156.4f, camFocusX, camFocusY, camZoom, false, 0.95f, 0.95f);
            if (sserafimVis[2]) charChaewon.drawVSlice(687.0f, 98.0f, camFocusX, camFocusY, camZoom, false, 0.95f, 0.95f);
            if (sserafimVis[3]) charEunchae.drawVSlice(770.0f, 675.0f, camFocusX, camFocusY, camZoom, false, 0.97f, 0.97f);
            int lipFrame = std::max(0, (int)((songPosition / 1000.0f) * 24.0f) - 1);
            auto drawLipTracked = [&](SparrowAtlas &at, DynamicCharacter &ch, int charIdx, float footX, float footY, bool activeSing, bool isPlayerSlot, bool flipLip, float scX = 1.0f, float scY = 1.0f) {
                if (at.anims.empty() || ch.baseFrameW <= 1.0f) return;
                int chFrame = std::max(0, (int)((ch.animTimer / 1000.0f) * 24.0f));
                float rx = 0.5f, ry = 0.25f;
                if (!getSserafimMouthRel(charIdx, ch.currentState, chFrame, ch.loopCurrent, rx, ry)) return;
                float animOffX = 0.0f, animOffY = 0.0f;
                auto itA = ch.def.anims.find(ch.currentState);
                if (itA != ch.def.anims.end()) { animOffX = itA->second.offsetX; animOffY = itA->second.offsetY; }
                bool chFlip = isPlayerSlot ? (!ch.def.flipX) : ch.def.flipX;
                float effRx = chFlip ? (1.0f - rx) : rx;
                float wx = footX - (ch.baseFrameW * 0.5f) + ch.def.offsetX - animOffX + effRx * ch.baseFrameW;
                float wy = footY - ch.baseFrameH + ch.def.offsetY - animOffY + ry * ch.baseFrameH;
                float lSc = camZoom * VITA_VIEW_SCALE * 0.62f;
                float lx, ly;
                worldToVitaScreen(wx, wy, camFocusX, camFocusY, scX, scY, camZoom, lx, ly);
                const auto &fVec = at.anims.begin()->second;
                if (!fVec.empty()) {
                    lx -= (fVec[0].w * lSc) * 0.5f;
                    ly -= (fVec[0].h * lSc) * 0.5f;
                }
                at.drawFrame(at.anims.begin()->first, activeSing ? lipFrame : 0, lx, ly, lSc, lSc, flipLip, false);
            };
            bool yunjinOut = sserafimYunjinCanDance && charYunjin.currentState != "doorclosed" && charYunjin.currentState != "kick1" && charYunjin.currentState != "kick2";
            if (sserafimVis[0] && yunjinOut) drawLipTracked(atlas_sserafimLipYunjin, charYunjin,  0, -525.7f, 156.4f, sserafimSing[0], false, false, 0.95f, 0.95f);
            if (sserafimVis[1]) drawLipTracked(atlas_sserafimLip,       charDad,     1, curStage.def.dadX, curStage.def.dadY, sserafimSing[1], false, true);
            if (sserafimVis[2]) drawLipTracked(atlas_sserafimLip,       charChaewon, 2, 687.0f,  98.0f,  sserafimSing[2], false, false, 0.95f, 0.95f);
            if (sserafimVis[3]) drawLipTracked(atlas_sserafimLip,       charEunchae, 3, 770.0f,  675.0f, sserafimSing[3], false, false, 0.97f, 0.97f);
            bool sakuraMouthSing = sserafimSing[4] && charBF.currentState.find("-bf1") == std::string::npos && charBF.currentState.find("-bf2") == std::string::npos;
            if (sserafimVis[4]) drawLipTracked(atlas_sserafimLip,       charBF,      4, curStage.def.bfX,  curStage.def.bfY,  sakuraMouthSing, true,  true, 1.0f, 1.0f);
        }
        // 7. Prop in primo piano (zIndex >= bfZ)
        curStage.drawLayerRange(curStage.def.bfZ, 10000, camFocusX, camFocusY, camZoom, stageAnimTimer);
        if (isSserafimStage) {
            if (sserafimCoverVis) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 255));
            if (sserafimFlashAlpha > 0.01f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(255, 255, 255, (int)(sserafimFlashAlpha * 255.0f)));
        }

        // Strumline & Note (con supporto Pixel UI per Week 6)
        const bool usePixNotes = (isPixelStage && !atlas_notesPixel.anims.empty());
        const char *pixStatic[4]  = {"staticLeft",  "staticDown",  "staticUp",  "staticRight"};
        const char *pixPress[4]   = {"pressedLeft", "pressedDown", "pressedUp", "pressedRight"};
        const char *pixConfirm[4] = {"confirmLeft", "confirmDown", "confirmUp", "confirmRight"};
        const char *pixNotes[4]   = {"noteLeft",    "noteDown",    "noteUp",    "noteRight"};
        const uint32_t pixHoldCols[4] = {(uint32_t)RGBA8(194, 75, 153, 200), (uint32_t)RGBA8(0, 255, 255, 200), (uint32_t)RGBA8(18, 250, 5, 200), (uint32_t)RGBA8(249, 57, 63, 200)};

        for (int lane = 0; lane < 4; lane++) {
            float ox = oppStrumX + (lane * oppSpacing);
            float px = plrStrumX + (lane * laneSpacing);
            if (usePixNotes) {
                if (oppConfirmTimer[lane] > 0.0f) atlas_notesPixel.drawFrame(pixConfirm[lane], 0, ox, oppStrumY, 2.3f, 2.3f);
                else atlas_notesPixel.drawFrame(pixStatic[lane], 0, ox, oppStrumY, 2.3f, 2.3f);

                if (laneConfirmTimer[lane] > 0.0f) atlas_notesPixel.drawFrame(pixConfirm[lane], 0, px, plrStrumY, 4.8f, 4.8f);
                else if (pressed[lane]) atlas_notesPixel.drawFrame(pixPress[lane], 0, px, plrStrumY, 4.8f, 4.8f);
                else atlas_notesPixel.drawFrame(pixStatic[lane], 0, px, plrStrumY, 4.8f, 4.8f);
            } else {
                if (oppConfirmTimer[lane] > 0.0f) atlas_notes.drawFrame(confirmArrows[lane], 0, ox - 5.0f, oppStrumY - 5.0f, 0.27f, 0.27f);
                else atlas_notes.drawFrame(staticArrows[lane], 0, ox, oppStrumY, 0.27f, 0.27f);

                if (laneConfirmTimer[lane] > 0.0f) atlas_notes.drawFrame(confirmArrows[lane], 0, px - 12.0f, plrStrumY - 12.0f, 0.58f, 0.58f);
                else if (pressed[lane]) atlas_notes.drawFrame(pressArrows[lane], 0, px, plrStrumY, 0.58f, 0.58f);
                else atlas_notes.drawFrame(staticArrows[lane], 0, px, plrStrumY, 0.58f, 0.58f);
            }
        }

        // Downscroll / Upscroll dinamico con cappuccio hold ruotato correttamente di 180°
        float pixelsPerMs = 0.3375f * chart.scrollSpeed;
        for (const auto &n : chart.notes) {
            if (!n.isPlayer) continue;
            float effTime = n.time + (float)optAudioOffset;
            float timeDiff = effTime - songPosition;
            float endTimeDiff = (effTime + n.length) - songPosition;
            if (endTimeDiff > -150.0f && timeDiff < 2000.0f) {
                float baseX = plrStrumX + (n.lane * laneSpacing);
                float noteY = optDownscroll ? (plrStrumY - (timeDiff * pixelsPerMs))
                                            : (plrStrumY + (timeDiff * pixelsPerMs));

                if (n.length > 0.0f) {
                    float clipY = plrStrumY + 42.0f;
                    float topHoldY, botHoldY;
                    if (optDownscroll) {
                        botHoldY = noteY + 42.0f;
                        if ((n.hit && n.holding) && botHoldY > clipY) botHoldY = clipY;
                        topHoldY = plrStrumY - (endTimeDiff * pixelsPerMs) + 42.0f;
                    } else {
                        topHoldY = noteY + 42.0f;
                        if ((n.hit && n.holding) && topHoldY < clipY) topHoldY = clipY;
                        botHoldY = plrStrumY + (endTimeDiff * pixelsPerMs) + 42.0f;
                    }
                    if (botHoldY > topHoldY) {
                        if (usePixNotes) {
                            float y0 = std::max(0.0f, topHoldY);
                            float y1 = std::min(544.0f, botHoldY);
                            if (y1 > y0) {
                                float hx = baseX + 27.0f;
                                float hh = y1 - y0;
                                if (optDownscroll) {
                                    vita2d_draw_rectangle(hx, y0 + 6.0f, 28.0f, std::max(0.0f, hh - 6.0f), RGBA8(20, 20, 35, 220));
                                    vita2d_draw_rectangle(hx + 4.0f, y0 + 6.0f, 20.0f, std::max(0.0f, hh - 6.0f), pixHoldCols[n.lane]);
                                    vita2d_draw_rectangle(hx + 10.0f, y0 + 6.0f, 8.0f, std::max(0.0f, hh - 6.0f), RGBA8(255, 255, 255, 110));
                                    vita2d_draw_rectangle(hx + 4.0f, y0, 20.0f, 6.0f, RGBA8(20, 20, 35, 220));
                                    vita2d_draw_rectangle(hx + 8.0f, y0 + 2.0f, 12.0f, 4.0f, pixHoldCols[n.lane]);
                                } else {
                                    vita2d_draw_rectangle(hx, y0, 28.0f, std::max(0.0f, hh - 6.0f), RGBA8(20, 20, 35, 220));
                                    vita2d_draw_rectangle(hx + 4.0f, y0, 20.0f, std::max(0.0f, hh - 6.0f), pixHoldCols[n.lane]);
                                    vita2d_draw_rectangle(hx + 10.0f, y0, 8.0f, std::max(0.0f, hh - 6.0f), RGBA8(255, 255, 255, 110));
                                    vita2d_draw_rectangle(hx + 4.0f, y1 - 6.0f, 20.0f, 6.0f, RGBA8(20, 20, 35, 220));
                                    vita2d_draw_rectangle(hx + 8.0f, y1 - 6.0f, 12.0f, 4.0f, pixHoldCols[n.lane]);
                                }
                            }
                        } else {
                            float stepY = 22.0f;
                            const SubTexture *endSt = atlas_notes.getFrame(holdEnds[n.lane], 0, false);
                            float capH = endSt ? (endSt->h * 0.58f) : 26.0f;
                            float capW = endSt ? (endSt->w * 0.58f) : 28.0f;
                            if (optDownscroll) {
                                for (float hy = topHoldY + capH * 0.8f; hy < botHoldY && hy < 544.0f; hy += stepY) {
                                    if (hy > -40.0f) atlas_notes.drawFrame(holdPieces[n.lane], 0, baseX + 29.0f, hy, 0.58f, 0.58f);
                                }
                                if (endSt && atlas_notes.tex && topHoldY > -60.0f && topHoldY < 560.0f) {
                                    vita2d_draw_texture_part_scale_rotate(
                                        atlas_notes.tex,
                                        baseX + 29.0f + capW * 0.5f,
                                        topHoldY + capH * 0.5f,
                                        endSt->x, endSt->y, endSt->w, endSt->h,
                                        0.58f, 0.58f, 3.14159265f
                                    );
                                }
                            } else {
                                for (float hy = topHoldY; hy < botHoldY - capH * 0.8f && hy < 544.0f; hy += stepY) {
                                    if (hy > -40.0f) atlas_notes.drawFrame(holdPieces[n.lane], 0, baseX + 29.0f, hy, 0.58f, 0.58f);
                                }
                                if (endSt && atlas_notes.tex && botHoldY > -60.0f && botHoldY < 600.0f) {
                                    vita2d_draw_texture_part_scale_rotate(
                                        atlas_notes.tex,
                                        baseX + 29.0f + capW * 0.5f,
                                        botHoldY - capH * 0.5f,
                                        endSt->x, endSt->y, endSt->w, endSt->h,
                                        0.58f, 0.58f, 0.0f
                                    );
                                }
                            }
                        }
                    }
                }
                if (!n.hit && noteY > -80.0f && noteY < 560.0f) {
                    unsigned int noteTint = isHazardNote(n.kind) ? RGBA8(220, 35, 55, 255) : 0xFFFFFFFF;
                    if (usePixNotes) atlas_notesPixel.drawFrame(pixNotes[n.lane], 0, baseX, noteY, 4.8f, 4.8f, false, true, noteTint);
                    else atlas_notes.drawFrame(coloredNotes[n.lane], 0, baseX, noteY, 0.58f, 0.58f, false, true, noteTint);
                }
            }
        }

        for (const auto &p : popups) {
            uint8_t a = (uint8_t)std::max(0.0f, std::min(255.0f, p.alpha));
            uint32_t tint = RGBA8(255, 255, 255, a);
            vita2d_texture *rt = tex_ratings[p.ratingType];
            if (rt) vita2d_draw_texture_tint_scale(rt, p.x, p.y, 0.52f, 0.52f, tint);
            if (p.comboVal > 0) {
                char cStr[16];
                snprintf(cStr, sizeof(cStr), "%03d", p.comboVal);
                for (int d = 0; cStr[d] != '\0'; d++) {
                    int digit = cStr[d] - '0';
                    if (digit >= 0 && digit <= 9 && tex_nums[digit]) {
                        vita2d_draw_texture_tint_scale(tex_nums[digit], p.x + 15.0f + d * 34.0f, p.y + 72.0f, 0.42f, 0.42f, tint);
                    }
                }
            }
        }

        if (!songStarted) {
            const char *cdLabels[4] = {"3", "2", "1", "GO!"};
            int idx = std::min(3, std::max(0, countdownStep - 1));
            alphabet.drawCentered(cdLabels[idx], 480.0f, 230.0f, 1.2f, countdownTimer + 5000.0f);
        }

        float barX = 250.0f, barY = 34.0f, barW = 460.0f, barH = 12.0f;
        vita2d_draw_rectangle(barX - 3, barY - 3, barW + 6, barH + 6, RGBA8(0, 0, 0, 255));
        vita2d_draw_rectangle(barX, barY, barW, barH, RGBA8(255, 0, 0, 255));
        float clampedHealth = std::max(0.0f, std::min(2.0f, health));
        float bfWidth = (clampedHealth / 2.0f) * barW;
        vita2d_draw_rectangle(barX + (barW - bfWidth), barY, bfWidth, barH, RGBA8(102, 255, 51, 255));

        float splitX = barX + (barW - bfWidth);
        std::string dadIconId = !charDad.def.healthIcon.empty() ? charDad.def.healthIcon : songs[selectedSong].opponent;
        std::string bfIconId  = !charBF.def.healthIcon.empty()  ? charBF.def.healthIcon  : songs[selectedSong].player;
        vita2d_texture *icDad = getCharIcon(dadIconId);
        vita2d_texture *icBf  = getCharIcon(bfIconId);

        if (icDad) {
            int fullW = vita2d_texture_get_width(icDad);
            int fullH = vita2d_texture_get_height(icDad);
            bool twoFrames = (fullW >= fullH * 2);
            int iw = twoFrames ? (fullW / 2) : fullW;
            int srcX = (twoFrames && clampedHealth > 1.6f) ? iw : 0;
            float sc = (68.0f / (float)fullH) * iconBeatScale;
            vita2d_draw_texture_part_scale(icDad, splitX - (iw * sc) + 12.0f, barY + 7.0f - (fullH * sc) * 0.5f, srcX, 0, iw, fullH, sc, sc);
        }
        if (icBf) {
            int fullW = vita2d_texture_get_width(icBf);
            int fullH = vita2d_texture_get_height(icBf);
            bool twoFrames = (fullW >= fullH * 2);
            int iw = twoFrames ? (fullW / 2) : fullW;
            int srcX = (twoFrames && clampedHealth < 0.4f) ? iw : 0;
            float sc = (68.0f / (float)fullH) * iconBeatScale;
            vita2d_draw_texture_part_scale(icBf, splitX - 12.0f + (iw * sc), barY + 7.0f - (fullH * sc) * 0.5f, srcX, 0, iw, fullH, -sc, sc);
        }

        vita2d_pgf_draw_textf(font, 410, 68, RGBA8(255, 255, 255, 255), 0.78f,
                              "Score: %d   |   Misses: %d", score, misses);
        // Pulsante Pausa || in alto a destra (toccabile)
        vita2d_draw_rectangle(892, 18, 16, 42, RGBA8(0, 0, 0, 190));
        vita2d_draw_rectangle(916, 18, 16, 42, RGBA8(0, 0, 0, 190));
        vita2d_draw_rectangle(895, 21, 10, 36, RGBA8(255, 255, 255, 235));
        vita2d_draw_rectangle(919, 21, 10, 36, RGBA8(255, 255, 255, 235));

        if (fadeAlpha > 0.0f) vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, (uint8_t)fadeAlpha));
        if (optShowFps) {
            char fpsBuf[32];
            snprintf(fpsBuf, sizeof(fpsBuf), "FPS: %d", (int)(fpsSmooth + 0.5f));
            vita2d_draw_rectangle(8, 514, 92, 24, RGBA8(0, 0, 0, 170));
            vita2d_pgf_draw_text(font, 14, 532, RGBA8(0, 255, 180, 255), 0.85f, fpsBuf);
        }
        vita2d_end_drawing();
        vita2d_swap_buffers();
        sceDisplayWaitVblankStart();
    }

    mixer.stopAll();
    curStage.unload();
    charBF.unload();
    charDad.unload();
    charGF.unload();
    SDL_CloseAudio();
    vita2d_wait_rendering_done();
    if (pixelFont) vita2d_free_font(pixelFont);
    vita2d_free_pgf(font);
    vita2d_fini();
    SDL_Quit();

    sceKernelExitProcess(0);
    return 0;
}
