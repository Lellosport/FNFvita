#include "PreBootLauncher.hpp"
#include "ModOptimizer.hpp"
#include "ModStore.hpp"

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/touch.h>
#include <vita2d.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {
    constexpr int SCREEN_W = 960;
    constexpr int SCREEN_H = 544;

    const unsigned int COL_BG          = RGBA8(18, 18, 30, 255);
    const unsigned int COL_PANEL       = RGBA8(30, 32, 52, 255);
    const unsigned int COL_BTN         = RGBA8(42, 46, 74, 255);
    const unsigned int COL_BTN_SEL     = RGBA8(0, 170, 230, 255);
    const unsigned int COL_BTN_PLAY    = RGBA8(46, 185, 95, 255);
    const unsigned int COL_WARN        = RGBA8(255, 190, 60, 255);
    const unsigned int COL_ERR         = RGBA8(240, 80, 90, 255);
    const unsigned int COL_OK          = RGBA8(70, 220, 130, 255);
    const unsigned int COL_TEXT        = RGBA8(245, 245, 255, 255);
    const unsigned int COL_SUBTEXT     = RGBA8(170, 175, 200, 255);

    struct Rect { float x, y, w, h; };

    bool PointInRect(float px, float py, const Rect& r) {
        return px >= r.x && px <= (r.x + r.w) && py >= r.y && py <= (r.y + r.h);
    }

    void DrawCenteredText(vita2d_pgf* font, float cx, float y, unsigned int color, float scale, const std::string& text) {
        int w = vita2d_pgf_text_width(font, scale, text.c_str());
        vita2d_pgf_draw_text(font, static_cast<int>(cx - w * 0.5f), static_cast<int>(y), color, scale, text.c_str());
    }

    std::string TruncateText(const std::string& s, size_t maxChars) {
        if (s.size() <= maxChars) return s;
        if (maxChars <= 3) return s.substr(0, maxChars);
        return s.substr(0, maxChars - 3) + "...";
    }

    void DrawProgressOverlay(vita2d_pgf* font,
                             const std::string& phase,
                             const std::string& status,
                             float progress01) {
        float clamped = std::max(0.0f, std::min(1.0f, progress01));
        int pct = static_cast<int>(clamped * 100.0f + 0.5f);

        vita2d_start_drawing();
        vita2d_clear_screen();
        vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, COL_BG);

        // Pannello centrale
        vita2d_draw_rectangle(110, 150, 740, 240, COL_PANEL);
        vita2d_draw_rectangle(110, 150, 740, 6, COL_BTN_SEL);

        DrawCenteredText(font, SCREEN_W * 0.5f, 205, COL_TEXT, 1.35f, phase);
        DrawCenteredText(font, SCREEN_W * 0.5f, 245, COL_SUBTEXT, 0.92f, TruncateText(status, 68));

        // Barra di progresso
        const float barX = 160.0f, barY = 278.0f, barW = 640.0f, barH = 32.0f;
        vita2d_draw_rectangle(barX - 2, barY - 2, barW + 4, barH + 4, RGBA8(90, 100, 135, 255));
        vita2d_draw_rectangle(barX, barY, barW, barH, RGBA8(16, 18, 28, 255));
        if (clamped > 0.0f) {
            vita2d_draw_rectangle(barX, barY, barW * clamped, barH, COL_BTN_SEL);
        }

        char pctBuf[32];
        std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", pct);
        DrawCenteredText(font, SCREEN_W * 0.5f, barY + 23, COL_TEXT, 0.95f, pctBuf);

        DrawCenteredText(font, SCREEN_W * 0.5f, 355, COL_SUBTEXT, 0.82f,
                         "Please wait, do not close the application...");

        vita2d_end_drawing();
        vita2d_swap_buffers();
        sceDisplayWaitVblankStart();
    }
}

PreBootLauncher::PreBootLauncher(ModManager& mgr) : modManager(mgr) {}

bool PreBootLauncher::Run() {
    vita2d_pgf* font = vita2d_load_default_pgf();
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);

    ModStore store;
    std::vector<StoreModEntry> catalog;
    bool catalogLoaded = false;
    std::string storeStatusMsg;
    unsigned int storeStatusCol = COL_SUBTEXT;

    auto progressCb = [&](const std::string& phase, const std::string& status, float pct) {
        DrawProgressOverlay(font, phase, status, pct);
    };

    auto refreshCatalog = [&]() {
        std::string err;
        if (store.FetchCatalog(catalog, err, progressCb)) {
            catalogLoaded = true;
            storeStatusMsg = "Loaded " + std::to_string(catalog.size()) + " mod(s) from GitHub catalog.";
            storeStatusCol = COL_OK;
        } else {
            catalogLoaded = false;
            storeStatusMsg = err;
            storeStatusCol = COL_ERR;
        }
    };

    enum class Screen { Home, Mods, Store };
    Screen currentScreen = Screen::Home;

    int homeSelection = 0; // 0 = Play Game, 1 = Mods & Store
    int modCursor = 0;     // 0 = Vanilla, 1..N = Mods
    int modScroll = 0;
    int storeCursor = 0;
    int storeScroll = 0;

    SceCtrlData pad{}, oldPad{};
    bool wasTouching = false;

    const Rect btnPlay = { 230.0f, 220.0f, 500.0f, 82.0f };
    const Rect btnMods = { 230.0f, 326.0f, 500.0f, 82.0f };

    while (true) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned int pressed = pad.buttons & ~oldPad.buttons;
        oldPad = pad;

        SceTouchData touch{};
        sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1);
        bool isTouching = (touch.reportNum > 0);
        bool touchTapped = (isTouching && !wasTouching);
        float tx = isTouching ? (touch.report[0].x * 0.5f) : -1.0f;
        float ty = isTouching ? (touch.report[0].y * 0.5f) : -1.0f;
        wasTouching = isTouching;

        // --- INPUT ---
        if (currentScreen == Screen::Home) {
            if (pressed & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
                homeSelection = 1 - homeSelection;
            }
            if (pressed & SCE_CTRL_CROSS) {
                if (homeSelection == 0) break; // Avvia il gioco
                else {
                    modManager.ScanMods();
                    modManager.LoadConfig();
                    currentScreen = Screen::Mods;
                }
            }
            if (touchTapped) {
                if (PointInRect(tx, ty, btnPlay)) {
                    break;
                } else if (PointInRect(tx, ty, btnMods)) {
                    modManager.ScanMods();
                    modManager.LoadConfig();
                    currentScreen = Screen::Mods;
                }
            }
        } else if (currentScreen == Screen::Mods) {
            const auto& mods = modManager.GetMods();
            int totalItems = static_cast<int>(mods.size()) + 1; // +1 per Vanilla

            if (pressed & SCE_CTRL_UP) {
                modCursor = (modCursor > 0) ? (modCursor - 1) : (totalItems - 1);
            } else if (pressed & SCE_CTRL_DOWN) {
                modCursor = (modCursor + 1) % totalItems;
            } else if (pressed & SCE_CTRL_CROSS) {
                if (modCursor == 0) {
                    modManager.DisableAllMods();
                } else {
                    modManager.ToggleMod(static_cast<size_t>(modCursor - 1));
                }
            } else if (pressed & SCE_CTRL_SQUARE) {
                modManager.SetMultiMod(!modManager.IsMultiModEnabled());
            } else if (pressed & SCE_CTRL_TRIANGLE) {
                currentScreen = Screen::Store;
                storeCursor = 0;
                storeScroll = 0;
                if (!catalogLoaded) {
                    refreshCatalog();
                }
            } else if (pressed & SCE_CTRL_CIRCLE) {
                currentScreen = Screen::Home;
            }

            if (modCursor < modScroll) modScroll = modCursor;
            if (modCursor >= modScroll + 6) modScroll = modCursor - 5;
        } else if (currentScreen == Screen::Store) {
            if (pressed & SCE_CTRL_CIRCLE) {
                currentScreen = Screen::Mods;
            } else if (pressed & SCE_CTRL_TRIANGLE) {
                refreshCatalog();
                storeCursor = 0;
                storeScroll = 0;
            } else if (!catalog.empty()) {
                int total = static_cast<int>(catalog.size());
                if (pressed & SCE_CTRL_UP) {
                    storeCursor = (storeCursor > 0) ? (storeCursor - 1) : (total - 1);
                } else if (pressed & SCE_CTRL_DOWN) {
                    storeCursor = (storeCursor + 1) % total;
                } else if (pressed & SCE_CTRL_CROSS) {
                    const auto& selMod = catalog[storeCursor];
                    std::string err;
                    if (store.DownloadAndInstallMod(selMod, err, progressCb)) {
                        modManager.ScanMods();
                        modManager.LoadConfig();
                        storeStatusMsg = "Installed & optimized: " + selMod.title + "!";
                        storeStatusCol = COL_OK;
                    } else {
                        storeStatusMsg = "Install failed: " + err;
                        storeStatusCol = COL_ERR;
                    }
                }
                if (storeCursor < storeScroll) storeScroll = storeCursor;
                if (storeCursor >= storeScroll + 5) storeScroll = storeCursor - 4;
            }
        }

        // --- RENDERING ---
        vita2d_start_drawing();
        vita2d_clear_screen();
        vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, COL_BG);

        if (currentScreen == Screen::Home) {
            DrawCenteredText(font, SCREEN_W * 0.5f, 80, COL_TEXT, 1.6f, "FRIDAY NIGHT FUNKIN' - PS VITA");
            DrawCenteredText(font, SCREEN_W * 0.5f, 125, COL_BTN_SEL, 1.0f,
                             "Active: " + modManager.GetActiveSummary());

            // Pulsante Play Game
            unsigned int playCol = (homeSelection == 0) ? COL_BTN_PLAY : COL_BTN;
            vita2d_draw_rectangle(btnPlay.x, btnPlay.y, btnPlay.w, btnPlay.h, playCol);
            DrawCenteredText(font, SCREEN_W * 0.5f, btnPlay.y + 52, COL_TEXT, 1.3f, "PLAY GAME");

            // Pulsante Mods & Store
            unsigned int modsCol = (homeSelection == 1) ? COL_BTN_SEL : COL_BTN;
            vita2d_draw_rectangle(btnMods.x, btnMods.y, btnMods.w, btnMods.h, modsCol);
            DrawCenteredText(font, SCREEN_W * 0.5f, btnMods.y + 52, COL_TEXT, 1.3f, "MODS & STORE");

            DrawCenteredText(font, SCREEN_W * 0.5f, 470, COL_SUBTEXT, 0.85f,
                             "Note: To change mods after launching, close and reopen the game.");
            DrawCenteredText(font, SCREEN_W * 0.5f, 505, COL_SUBTEXT, 0.85f,
                             "[D-Pad] Select   [X] / Touch: Confirm");
        } else if (currentScreen == Screen::Mods) {
            vita2d_draw_rectangle(0, 0, SCREEN_W, 64, COL_PANEL);
            vita2d_pgf_draw_text(font, 28, 42, COL_TEXT, 1.25f, "MOD MANAGER");

            std::string multiLabel = modManager.IsMultiModEnabled()
                ? "[Square] Multi-Mod: ON (Experimental)"
                : "[Square] Multi-Mod: OFF (1 Mod Only)";
            vita2d_pgf_draw_text(font, 530, 42,
                                 modManager.IsMultiModEnabled() ? COL_WARN : COL_SUBTEXT,
                                 0.95f, multiLabel.c_str());

            if (modManager.IsMultiModEnabled()) {
                vita2d_draw_rectangle(28, 72, SCREEN_W - 56, 30, RGBA8(90, 60, 15, 255));
                vita2d_pgf_draw_text(font, 40, 93, COL_WARN, 0.82f,
                                     "Warning: Enabling multiple mods at once is not guaranteed to work and may cause crashes.");
            }

            const auto& mods = modManager.GetMods();
            int totalItems = static_cast<int>(mods.size()) + 1;
            float startY = modManager.IsMultiModEnabled() ? 114.0f : 84.0f;

            for (int i = 0; i < 6 && (modScroll + i) < totalItems; ++i) {
                int idx = modScroll + i;
                float y = startY + i * 58.0f;
                bool isSel = (idx == modCursor);

                vita2d_draw_rectangle(28, y, SCREEN_W - 56, 50, isSel ? COL_BTN_SEL : COL_PANEL);

                if (idx == 0) {
                    bool isVanilla = (modManager.GetActiveSummary() == "Vanilla (No Mods)");
                    std::string label = std::string(isVanilla ? "[ACTIVE] " : "         ") + "Vanilla (Original Game - No Mods)";
                    vita2d_pgf_draw_text(font, 44, static_cast<int>(y + 33), COL_TEXT, 1.0f, label.c_str());
                } else {
                    const auto& m = mods[idx - 1];
                    std::string prefix = m.enabled ? "[ON]  " : "[OFF] ";
                    bool opt = ModOptimizer::IsModOptimized(std::string(ModManager::MODS_DIR) + m.folderName);
                    std::string tag = opt ? "" : " [Needs Opt]";
                    std::string label = prefix + m.title + "  (by " + m.author + ")" + tag;
                    vita2d_pgf_draw_text(font, 44, static_cast<int>(y + 33), COL_TEXT, 1.0f, TruncateText(label, 74).c_str());
                }
            }

            if (mods.empty()) {
                DrawCenteredText(font, SCREEN_W * 0.5f, 260, COL_SUBTEXT, 1.0f,
                                 "No mods found in ux0:data/FNFVita/mods/");
            }

            vita2d_draw_rectangle(0, SCREEN_H - 48, SCREEN_W, 48, COL_PANEL);
            vita2d_pgf_draw_text(font, 28, SCREEN_H - 16, COL_TEXT, 0.88f,
                                 "[X] Toggle Mod   [Triangle] Download Mods (Store)   [O] Back to Launcher");
        } else if (currentScreen == Screen::Store) {
            vita2d_draw_rectangle(0, 0, SCREEN_W, 64, COL_PANEL);
            vita2d_pgf_draw_text(font, 28, 42, COL_TEXT, 1.25f, "GAMEBANANA MOD STORE");
            vita2d_pgf_draw_text(font, 595, 42, COL_SUBTEXT, 0.88f, "Catalog: GitHub (.zip only)");

            if (!storeStatusMsg.empty()) {
                vita2d_draw_rectangle(28, 72, SCREEN_W - 56, 28, RGBA8(24, 26, 42, 255));
                vita2d_pgf_draw_text(font, 40, 92, storeStatusCol, 0.82f, TruncateText(storeStatusMsg, 86).c_str());
            }

            if (catalog.empty()) {
                DrawCenteredText(font, SCREEN_W * 0.5f, 235, COL_SUBTEXT, 1.0f,
                                 "No mods loaded from remote catalog.");
                DrawCenteredText(font, SCREEN_W * 0.5f, 270, COL_SUBTEXT, 0.85f,
                                 "Press [Triangle] to retry or set a custom URL in ux0:data/FNFVita/store_url.txt");
            } else {
                const float listY = 108.0f;
                for (int i = 0; i < 5 && (storeScroll + i) < static_cast<int>(catalog.size()); ++i) {
                    int idx = storeScroll + i;
                    const auto& e = catalog[idx];
                    float y = listY + i * 52.0f;
                    bool isSel = (idx == storeCursor);

                    vita2d_draw_rectangle(28, y, SCREEN_W - 56, 46, isSel ? COL_BTN_SEL : COL_PANEL);

                    char szBuf[32] = "";
                    if (e.sizeMb > 0.05f) std::snprintf(szBuf, sizeof(szBuf), "  [%.1f MB]", e.sizeMb);
                    std::string line = e.title + " v" + e.version + "  -  by " + e.author + szBuf;
                    vita2d_pgf_draw_text(font, 44, static_cast<int>(y + 30), COL_TEXT, 0.96f, TruncateText(line, 76).c_str());
                }

                // Pannello dettagli + attribuzione GameBanana per la mod selezionata
                const auto& cur = catalog[storeCursor];
                vita2d_draw_rectangle(28, 376, SCREEN_W - 56, 112, COL_PANEL);
                vita2d_pgf_draw_text(font, 42, 400, COL_TEXT, 0.92f,
                                     TruncateText(cur.title + " (Author: " + cur.author + ")", 80).c_str());
                vita2d_pgf_draw_text(font, 42, 428, COL_SUBTEXT, 0.82f,
                                     TruncateText(cur.description.empty() ? "No description." : cur.description, 88).c_str());
                std::string gbSrc = cur.gamebananaUrl.empty()
                    ? "Source: GameBanana / Community Catalog"
                    : ("Source (GameBanana): " + cur.gamebananaUrl);
                vita2d_pgf_draw_text(font, 42, 456, COL_WARN, 0.78f, TruncateText(gbSrc, 92).c_str());
            }

            vita2d_draw_rectangle(0, SCREEN_H - 48, SCREEN_W, 48, COL_PANEL);
            vita2d_pgf_draw_text(font, 28, SCREEN_H - 16, COL_TEXT, 0.88f,
                                 "[X] Download & Install   [Triangle] Refresh Catalog   [O] Back to Mod Manager");
        }

        vita2d_end_drawing();
        vita2d_swap_buffers();
        sceDisplayWaitVblankStart();
    }

    // Libera lo stack di rete prima di avviare il gioco (risparmia ~3 MB RAM)
    store.ShutdownNetwork();

    // Ottimizza eventuali mod attive copiate manualmente in ux0:data/FNFVita/mods/ non ancora ottimizzate
    ModOptimizer::OptimizeEnabledMods(modManager, progressCb);

    if (font) vita2d_free_pgf(font);
    return true;
}
