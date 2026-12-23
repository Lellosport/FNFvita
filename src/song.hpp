#pragma once
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>
#include <algorithm>
#include <map>
#include "json.hpp"
#include "ModManager.hpp"

using json = nlohmann::json;

struct NoteData {
    float time;
    int lane;
    float length;
    bool isPlayer;
    std::string kind = "";
    bool hit = false;
    bool missed = false;
    bool holding = false;
};

struct EventData {
    float time;
    std::string type;
    int target = 0;
    float camX = 0.0f, camY = 0.0f;
    bool hasCamCoords = false;
    std::string anim;
    std::string str1, str2;
    float val1 = 0.0f, val2 = 0.0f;
    bool flag = false;
    std::string mode;
    std::vector<bool> boolArr;
    std::vector<unsigned int> colorArr;
    std::vector<float> durArr;
    std::vector<float> intArr;
    bool triggered = false;
};

struct SongEntry {
    std::string id;
    std::string title;
    std::string artist;
    std::string opponent;
    std::string player;
    std::string girlfriend;
    std::string stage;
    std::string playerVocal;
    std::string opponentVocal;
    std::string chartDir;
    std::string audioDir;
    int weekOrder = 99;
};

struct WeekEntry {
    std::string id;
    std::string name;
    std::string titleAsset;
    std::vector<std::string> songs;
    std::string oppPropAsset;
    std::string bfPropAsset;
    std::string gfPropAsset;
};

struct CharAnimDef {
    std::string prefix;
    std::string assetPath; // Per personaggi renderType="multisparrow"
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float fps = 24.0f;
    bool looped = false;
};

struct CharacterDef {
    std::string id;
    std::string assetPath;
    std::string healthIcon;
    bool flipX = false;
    bool isPixel = false;
    float scale = 1.0f;
    float offsetX = 0.0f;
    float offsetY = 0.0f;
    float camOffX = 0.0f;
    float camOffY = 0.0f;
    std::map<std::string, CharAnimDef> anims;
};

struct StagePropDef {
    std::string name;
    std::string assetPath;
    std::string idlePrefix;
    float posX = 0.0f;
    float posY = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    float scrollX = 1.0f;
    float scrollY = 1.0f;
    float alpha = 1.0f;
    int zIndex = 10;
    bool isPixel = false;
};

struct StageDef {
    std::string id;
    std::string directory;
    float cameraZoom = 1.0f;
    float bfX = 989.5f, bfY = 885.0f, bfCamX = -100.0f, bfCamY = -100.0f;
    float dadX = 335.0f, dadY = 885.0f, dadCamX = 150.0f, dadCamY = -100.0f;
    float gfX = 751.5f, gfY = 787.0f;
    int bfZ = 300, dadZ = 200, gfZ = 100;
    std::vector<StagePropDef> props;
};

struct PicoShootEvent {
    float time;
    int dir;
    bool triggered = false;
};

struct LoadedChart {
    std::string songName = "Bopeebo";
    float bpm = 100.0f;
    float scrollSpeed = 1.0f;
    std::vector<NoteData> notes;
    std::vector<EventData> events;
    std::vector<PicoShootEvent> picoEvents;
};

struct DialogueLine {
    std::string speaker;
    std::string text;
};

inline bool fileExistsRaw(const std::string &path) {
    SceIoStat st{};
    return sceIoGetstat(path.c_str(), &st) >= 0;
}

inline bool fileExists(const std::string &path) {
    std::string resolved = g_modManager.ResolveAssetPath(path);
    SceIoStat st{};
    return sceIoGetstat(resolved.c_str(), &st) >= 0;
}

inline std::string getAssetRoot() {
    if (fileExistsRaw("ux0:data/FNFVita/assets/data/songs")) {
        return "ux0:data/FNFVita/assets";
    }
    return "app0:/assets";
}

inline std::string readTextFile(const std::string &path) {
    std::string resolved = g_modManager.ResolveAssetPath(path);
    FILE *f = fopen(resolved.c_str(), "rb");
    if (!f) return "";
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return ""; }
    std::string buf(sz, '\0');
    fread(&buf[0], 1, sz, f);
    fclose(f);
    return buf;
}

// Risolve automaticamente il file OGG della voce anche se il personaggio ha un suffisso (-car, -angry, -christmas, -dark)
inline std::string resolveVoicePath(const std::string &audioDir, const std::string &vocalId, const std::string &fallbackId) {
    std::string base = vocalId;
    size_t dash = base.find('-');
    std::string shortId = (dash != std::string::npos) ? base.substr(0, dash) : base;

    std::vector<std::string> candidates = {
        audioDir + "/Voices-" + vocalId + ".ogg",
        audioDir + "/Voices-" + shortId + ".ogg",
        audioDir + "/Voices-" + fallbackId + ".ogg"
    };
    for (const auto &c : candidates) {
        if (fileExists(c)) return c;
    }
    return "";
}

inline void parseSongMetadata(const std::string &metaPath, SongEntry &entry) {
    std::string raw = readTextFile(metaPath);
    if (raw.empty()) return;
    json j = json::parse(raw, nullptr, false);
    if (j.is_discarded()) return;

    if (j.contains("songName") && j["songName"].is_string()) entry.title = j["songName"].get<std::string>();
    if (j.contains("artist") && j["artist"].is_string()) entry.artist = j["artist"].get<std::string>();
    if (j.contains("playData") && j["playData"].is_object()) {
        auto &pd = j["playData"];
        if (pd.contains("stage") && pd["stage"].is_string()) entry.stage = pd["stage"].get<std::string>();
        if (pd.contains("characters") && pd["characters"].is_object()) {
            auto &ch = pd["characters"];
            if (ch.contains("player") && ch["player"].is_string()) entry.player = ch["player"].get<std::string>();
            if (ch.contains("opponent") && ch["opponent"].is_string()) entry.opponent = ch["opponent"].get<std::string>();
            if (ch.contains("girlfriend") && ch["girlfriend"].is_string()) entry.girlfriend = ch["girlfriend"].get<std::string>();
            if (ch.contains("playerVocals") && ch["playerVocals"].is_array() && !ch["playerVocals"].empty())
                entry.playerVocal = ch["playerVocals"][0].get<std::string>();
            if (ch.contains("opponentVocals") && ch["opponentVocals"].is_array() && !ch["opponentVocals"].empty())
                entry.opponentVocal = ch["opponentVocals"][0].get<std::string>();
        }
    }
    if (entry.playerVocal.empty()) entry.playerVocal = entry.player.empty() ? "bf" : entry.player;
    if (entry.opponentVocal.empty()) entry.opponentVocal = entry.opponent.empty() ? "dad" : entry.opponent;
}

inline std::vector<SongEntry> scanAvailableSongs() {
    std::vector<SongEntry> list;
    std::string root = getAssetRoot();

    const char *canonicalOrder[] = {
        "tutorial",
        "bopeebo", "fresh", "dadbattle",
        "spookeez", "south", "monster",
        "pico", "philly-nice", "blammed",
        "satin-panties", "high", "milf",
        "cocoa", "eggnog", "winter-horrorland",
        "senpai", "roses", "thorns",
        "ugh", "guns", "stress",
        "darnell", "lit-up", "2hot", "blazin",
        "spaghetti"
    };

    auto getOrder = [&](const std::string &id) {
        for (int i = 0; i < 27; i++) {
            if (id == canonicalOrder[i]) return i;
        }
        return 50;
    };

    auto scanDir = [&](const std::string &baseSongsData, const std::string &baseSongsAudio) {
        SceUID dfd = sceIoDopen(baseSongsData.c_str());
        if (dfd < 0) return;
        SceIoDirent dir{};
        while (sceIoDread(dfd, &dir) > 0) {
            if (dir.d_name[0] == '.') continue;
            if (SCE_S_ISDIR(dir.d_stat.st_mode)) {
                std::string id = dir.d_name;
                std::string cDir = baseSongsData + "/" + id;
                std::string aDir = baseSongsAudio + "/" + id;
                if (!fileExists(cDir + "/" + id + "-chart.json")) continue;

                bool exists = false;
                for (const auto &s : list) if (s.id == id) exists = true;
                if (exists) continue;

                SongEntry entry;
                entry.id = id;
                entry.title = id;
                entry.artist = "Kawai Sprite";
                entry.opponent = "dad";
                entry.player = "bf";
                entry.girlfriend = "gf";
                entry.stage = "mainStage";
                entry.playerVocal = "bf";
                entry.opponentVocal = "dad";
                entry.chartDir = cDir;
                entry.audioDir = fileExistsRaw(aDir + "/Inst.ogg") ? aDir : (root + "/songs/" + id);
                entry.weekOrder = getOrder(id);

                parseSongMetadata(cDir + "/" + id + "-metadata.json", entry);
                list.push_back(entry);
            }
        }
        sceIoDclose(dfd);
    };

    // 1. Scansiona prima le mod attive (cosi' possono aggiungere o sovrascrivere canzoni)
    for (const auto &m : g_modManager.GetMods()) {
        if (!m.enabled) continue;
        std::string mBase = std::string(ModManager::MODS_DIR) + m.folderName;
        scanDir(mBase + "/data/songs", mBase + "/songs");
        scanDir(mBase + "/assets/data/songs", mBase + "/assets/songs");
    }

    // 2. Canzoni utente e canzoni base
    scanDir("ux0:data/FNFVita/songs", "ux0:data/FNFVita/songs");
    scanDir(root + "/data/songs", root + "/songs");

    std::sort(list.begin(), list.end(), [](const SongEntry &a, const SongEntry &b) {
        if (a.weekOrder != b.weekOrder) return a.weekOrder < b.weekOrder;
        return a.id < b.id;
    });

    if (list.empty()) {
        SongEntry def{"bopeebo", "Bopeebo", "Kawai Sprite", "dad", "bf", "gf", "mainStage", "bf", "dad",
                      "app0:/assets/data/songs/bopeebo", "app0:/assets/songs/bopeebo", 1};
        list.push_back(def);
    }
    return list;
}

inline std::vector<WeekEntry> scanAvailableWeeks() {
    std::vector<WeekEntry> weeks;
    const char *order[] = {"tutorial", "week1", "week2", "week3", "week4", "week5", "week6", "week7", "weekend1", "sserafim"};

    // Unisce i file level/week tra assets base e mod attive tramite VFS
    std::vector<std::string> mergedFiles = g_modManager.ListMergedFiles("data/levels", ".json");
    std::vector<std::string> mergedWeeks = g_modManager.ListMergedFiles("data/weeks", ".json");
    mergedFiles.insert(mergedFiles.end(), mergedWeeks.begin(), mergedWeeks.end());

    auto extractId = [](const std::string &fullPath) -> std::string {
        size_t slash = fullPath.find_last_of('/');
        std::string fname = (slash != std::string::npos) ? fullPath.substr(slash + 1) : fullPath;
        if (fname.size() > 5 && fname.substr(fname.size() - 5) == ".json") {
            fname = fname.substr(0, fname.size() - 5);
        }
        return fname;
    };

    auto getWeekOrder = [&](const std::string &id) -> int {
        for (int i = 0; i < 10; i++) {
            if (id == order[i]) return i;
        }
        return 50;
    };

    std::map<std::string, std::string> byId;
    for (const auto &p : mergedFiles) {
        std::string id = extractId(p);
        if (!id.empty()) byId[id] = p;
    }

    std::vector<std::pair<std::string, std::string>> sortedList(byId.begin(), byId.end());
    std::sort(sortedList.begin(), sortedList.end(), [&](const auto &a, const auto &b) {
        int oa = getWeekOrder(a.first), ob = getWeekOrder(b.first);
        if (oa != ob) return oa < ob;
        return a.first < b.first;
    });

    for (const auto &kv : sortedList) {
        std::string raw = readTextFile(kv.second);
        if (raw.empty()) continue;
        json j = json::parse(raw, nullptr, false);
        if (j.is_discarded()) continue;
        WeekEntry we;
        we.id = kv.first;
        we.name = j.value("name", kv.first);
        we.titleAsset = j.value("titleAsset", std::string("storymenu/titles/") + kv.first);
        if (j.contains("songs") && j["songs"].is_array()) {
            for (auto &s : j["songs"]) {
                if (s.is_string()) we.songs.push_back(s.get<std::string>());
            }
        }
        if (j.contains("props") && j["props"].is_array()) {
            const auto &pr = j["props"];
            if (pr.size() >= 1 && pr[0].is_object() && pr[0].contains("assetPath") && pr[0]["assetPath"].is_string())
                we.oppPropAsset = pr[0]["assetPath"].get<std::string>();
            if (pr.size() >= 2 && pr[1].is_object() && pr[1].contains("assetPath") && pr[1]["assetPath"].is_string())
                we.bfPropAsset = pr[1]["assetPath"].get<std::string>();
            if (pr.size() >= 3 && pr[2].is_object() && pr[2].contains("assetPath") && pr[2]["assetPath"].is_string())
                we.gfPropAsset = pr[2]["assetPath"].get<std::string>();
        }
        if (!we.songs.empty()) weeks.push_back(we);
    }
    if (weeks.empty()) {
        weeks.push_back({"week1", "DADDY DEAREST", "storymenu/titles/week1", {"bopeebo"}});
    }
    return weeks;
}

inline bool loadCharacterDef(const std::string &charId, CharacterDef &out) {
    out = CharacterDef{};
    out.id = charId;
    std::string root = getAssetRoot();
    std::string raw = readTextFile(root + "/data/characters/" + charId + ".json");
    if (raw.empty()) return false;
    json j = json::parse(raw, nullptr, false);
    if (j.is_discarded()) return false;

    out.assetPath = j.value("assetPath", "characters/" + charId);
    if (j.contains("healthIcon") && j["healthIcon"].is_object() && j["healthIcon"].contains("id") && j["healthIcon"]["id"].is_string()) {
        out.healthIcon = j["healthIcon"]["id"].get<std::string>();
    }
    out.flipX = j.value("flipX", false);
    out.isPixel = j.value("isPixel", false);
    out.scale = j.value("scale", 1.0f);
    if (j.contains("offsets") && j["offsets"].is_array() && j["offsets"].size() >= 2) {
        out.offsetX = j["offsets"][0].get<float>();
        out.offsetY = j["offsets"][1].get<float>();
    }
    if (j.contains("cameraOffsets") && j["cameraOffsets"].is_array() && j["cameraOffsets"].size() >= 2) {
        out.camOffX = j["cameraOffsets"][0].get<float>();
        out.camOffY = j["cameraOffsets"][1].get<float>();
    }
    if (j.contains("animations") && j["animations"].is_array()) {
        for (auto &a : j["animations"]) {
            std::string name = a.value("name", "");
            std::string prefix = a.value("prefix", "");
            if (name.empty() || prefix.empty()) continue;
            CharAnimDef ad;
            ad.prefix = prefix;
            if (a.contains("assetPath") && a["assetPath"].is_string()) {
                ad.assetPath = a["assetPath"].get<std::string>();
            }
            ad.fps = a.value("frameRate", 24.0f);
            ad.looped = a.value("looped", false);
            if (a.contains("offsets") && a["offsets"].is_array() && a["offsets"].size() >= 2) {
                ad.offsetX = a["offsets"][0].get<float>();
                ad.offsetY = a["offsets"][1].get<float>();
            }
            out.anims[name] = ad;
        }
    }
    return true;
}

inline bool loadStageDef(const std::string &stageId, StageDef &out) {
    out = StageDef{};
    out.id = stageId;
    std::string root = getAssetRoot();
    std::string raw = readTextFile(root + "/data/stages/" + stageId + ".json");
    if (raw.empty()) return false;
    json j = json::parse(raw, nullptr, false);
    if (j.is_discarded()) return false;

    out.directory = j.value("directory", "shared");
    out.cameraZoom = j.value("cameraZoom", 1.0f);

    if (j.contains("characters") && j["characters"].is_object()) {
        auto &ch = j["characters"];
        if (ch.contains("bf")) {
            if (ch["bf"].contains("position")) {
                out.bfX = ch["bf"]["position"][0].get<float>();
                out.bfY = ch["bf"]["position"][1].get<float>();
            }
            if (ch["bf"].contains("cameraOffsets")) {
                out.bfCamX = ch["bf"]["cameraOffsets"][0].get<float>();
                out.bfCamY = ch["bf"]["cameraOffsets"][1].get<float>();
            }
            out.bfZ = ch["bf"].value("zIndex", 300);
        }
        if (ch.contains("dad")) {
            if (ch["dad"].contains("position")) {
                out.dadX = ch["dad"]["position"][0].get<float>();
                out.dadY = ch["dad"]["position"][1].get<float>();
            }
            if (ch["dad"].contains("cameraOffsets")) {
                out.dadCamX = ch["dad"]["cameraOffsets"][0].get<float>();
                out.dadCamY = ch["dad"]["cameraOffsets"][1].get<float>();
            }
            out.dadZ = ch["dad"].value("zIndex", 200);
        }
        if (ch.contains("gf")) {
            if (ch["gf"].contains("position")) {
                out.gfX = ch["gf"]["position"][0].get<float>();
                out.gfY = ch["gf"]["position"][1].get<float>();
            }
            out.gfZ = ch["gf"].value("zIndex", 100);
        }
    }

    if (j.contains("props") && j["props"].is_array()) {
        for (auto &p : j["props"]) {
            StagePropDef sp;
            sp.name = p.value("name", "");
            sp.assetPath = p.value("assetPath", "");
            if (sp.assetPath.empty() || sp.assetPath[0] == '#') continue;

            std::string blend = p.value("blend", "");
            if (blend == "add" || blend == "multiply" || blend == "screen" || blend == "overlay") continue;

            if (p.contains("position") && p["position"].is_array() && p["position"].size() >= 2) {
                sp.posX = p["position"][0].get<float>();
                sp.posY = p["position"][1].get<float>();
            }
            if (p.contains("scale")) {
                if (p["scale"].is_array() && p["scale"].size() >= 2) {
                    sp.scaleX = p["scale"][0].get<float>();
                    sp.scaleY = p["scale"][1].get<float>();
                } else if (p["scale"].is_number()) {
                    sp.scaleX = sp.scaleY = p["scale"].get<float>();
                }
            }
            if (p.contains("scroll") && p["scroll"].is_array() && p["scroll"].size() >= 2) {
                sp.scrollX = p["scroll"][0].get<float>();
                sp.scrollY = p["scroll"][1].get<float>();
            }
            sp.alpha = p.value("alpha", 1.0f);
            sp.zIndex = p.value("zIndex", 10);
            sp.isPixel = p.value("isPixel", false);

            std::string startAnim = p.value("startingAnimation", "");
            if (p.contains("animations") && p["animations"].is_array() && !p["animations"].empty()) {
                sp.idlePrefix = p["animations"][0].value("prefix", "");
                for (auto &a : p["animations"]) {
                    if (!startAnim.empty() && a.value("name", "") == startAnim) {
                        sp.idlePrefix = a.value("prefix", sp.idlePrefix);
                        break;
                    }
                }
            }
            out.props.push_back(sp);
        }
    }
    std::sort(out.props.begin(), out.props.end(), [](const StagePropDef &a, const StagePropDef &b) {
        return a.zIndex < b.zIndex;
    });
    return true;
}

inline std::vector<DialogueLine> loadSongDialogue(const std::string &songId) {
    std::vector<DialogueLine> lines;
    std::string root = getAssetRoot();
    std::string path = root + "/data/dialogue/conversations/" + songId + ".json";
    std::string raw = readTextFile(path);
    if (raw.empty()) return lines;

    json j = json::parse(raw, nullptr, false);
    if (j.is_discarded()) return lines;

    const json *arr = nullptr;
    if (j.is_array()) arr = &j;
    else if (j.contains("dialogue") && j["dialogue"].is_array()) arr = &j["dialogue"];

    if (arr) {
        for (auto &item : *arr) {
            DialogueLine dl;
            dl.speaker = item.value("speaker", "senpai");
            if (item.contains("text") && item["text"].is_array()) {
                for (auto &t : item["text"]) {
                    if (t.is_string()) dl.text += t.get<std::string>() + " ";
                }
            } else {
                dl.text = item.value("text", "");
            }
            if (!dl.text.empty()) lines.push_back(dl);
        }
    }
    return lines;
}

inline bool loadVSliceChart(const SongEntry &entry, const std::string &difficulty, LoadedChart &out) {
    out.notes.clear();
    out.events.clear();
    out.songName = entry.title;
    out.bpm = 100.0f;
    out.scrollSpeed = 1.0f;

    bool isErectDiff = (difficulty == "erect" || difficulty == "nightmare");
    std::string metaRaw = isErectDiff ? readTextFile(entry.chartDir + "/" + entry.id + "-metadata-erect.json") : "";
    if (metaRaw.empty()) metaRaw = readTextFile(entry.chartDir + "/" + entry.id + "-metadata.json");
    if (!metaRaw.empty()) {
        json jm = json::parse(metaRaw, nullptr, false);
        if (!jm.is_discarded() && jm.contains("timeChanges") && jm["timeChanges"].is_array() && !jm["timeChanges"].empty()) {
            out.bpm = jm["timeChanges"][0].value("bpm", 100.0f);
        }
    }

    std::string chartRaw = isErectDiff ? readTextFile(entry.chartDir + "/" + entry.id + "-chart-erect.json") : "";
    if (chartRaw.empty()) chartRaw = readTextFile(entry.chartDir + "/" + entry.id + "-chart.json");
    if (chartRaw.empty()) return false;
    json jc = json::parse(chartRaw, nullptr, false);
    if (jc.is_discarded()) return false;

    if (jc.contains("scrollSpeed") && jc["scrollSpeed"].is_object()) {
        if (jc["scrollSpeed"].contains(difficulty)) out.scrollSpeed = jc["scrollSpeed"][difficulty].get<float>();
        else if (jc["scrollSpeed"].contains("normal")) out.scrollSpeed = jc["scrollSpeed"]["normal"].get<float>();
    }

    if (jc.contains("events") && jc["events"].is_array()) {
        for (auto &ev : jc["events"]) {
            EventData ed;
            ed.time = ev.value("t", 0.0f);
            ed.type = ev.value("e", "");
            if (ev.contains("v")) {
                const auto &v = ev["v"];
                if (v.is_object()) {
                    if (v.contains("char") && v["char"].is_number()) ed.target = v["char"].get<int>();
                    if (v.contains("anim") && v["anim"].is_string()) ed.anim = v["anim"].get<std::string>();
                    if (v.contains("id") && v["id"].is_string()) ed.anim = v["id"].get<std::string>();
                    if (v.contains("target") && v["target"].is_string()) ed.str1 = v["target"].get<std::string>();
                    if (v.contains("character") && v["character"].is_string()) ed.str1 = v["character"].get<std::string>();
                    if (v.contains("newchar") && v["newchar"].is_string()) ed.str2 = v["newchar"].get<std::string>();
                    if (v.contains("strumline") && v["strumline"].is_string()) ed.str1 = v["strumline"].get<std::string>();
                    if (v.contains("notestyle") && v["notestyle"].is_string()) ed.str2 = v["notestyle"].get<std::string>();
                    if (v.contains("icon") && v["icon"].is_string()) ed.str2 = v["icon"].get<std::string>();
                    if (v.contains("x") && v["x"].is_number()) { ed.camX = v["x"].get<float>(); ed.hasCamCoords = true; }
                    if (v.contains("y") && v["y"].is_number()) { ed.camY = v["y"].get<float>(); ed.hasCamCoords = true; }
                    if (v.contains("zoom") && v["zoom"].is_number()) ed.val1 = v["zoom"].get<float>();
                    if (v.contains("amount") && v["amount"].is_number()) ed.val1 = v["amount"].get<float>();
                    if (v.contains("scroll") && v["scroll"].is_number()) ed.val1 = v["scroll"].get<float>();
                    if (v.contains("speed") && v["speed"].is_number()) ed.val1 = v["speed"].get<float>();
                    if (v.contains("intensity") && v["intensity"].is_number()) ed.val1 = v["intensity"].get<float>();
                    if (v.contains("rate") && v["rate"].is_number()) ed.val2 = v["rate"].get<float>();
                    if (v.contains("gamezoom")) {
                        if (v["gamezoom"].is_number()) ed.val1 = v["gamezoom"].get<float>();
                        else if (v["gamezoom"].is_string()) {
                            std::string gs = v["gamezoom"].get<std::string>();
                            ed.val1 = gs.empty() ? 0.015f : static_cast<float>(std::atof(gs.c_str()));
                        }
                    }
                    if (v.contains("hudzoom")) {
                        if (v["hudzoom"].is_number()) ed.val2 = v["hudzoom"].get<float>();
                        else if (v["hudzoom"].is_string()) {
                            std::string hs = v["hudzoom"].get<std::string>();
                            ed.val2 = hs.empty() ? 0.03f : static_cast<float>(std::atof(hs.c_str()));
                        }
                    }
                    if (v.contains("duration") && v["duration"].is_number()) ed.val2 = v["duration"].get<float>();
                    if (v.contains("mode") && v["mode"].is_string()) ed.mode = v["mode"].get<std::string>();
                    if (v.contains("final") && v["final"].is_boolean()) ed.flag = v["final"].get<bool>();
                    if (v.contains("enabled") && v["enabled"].is_boolean()) ed.flag = v["enabled"].get<bool>();
                    if (v.contains("visible") && v["visible"].is_boolean()) ed.flag = v["visible"].get<bool>();
                    if (v.contains("visible") && v["visible"].is_array()) {
                        for (const auto &b : v["visible"]) if (b.is_boolean()) ed.boolArr.push_back(b.get<bool>());
                    }
                    if (v.contains("singing") && v["singing"].is_array()) {
                        for (const auto &b : v["singing"]) if (b.is_boolean()) ed.boolArr.push_back(b.get<bool>());
                    }
                    if (v.contains("colors") && v["colors"].is_array()) {
                        for (const auto &cs : v["colors"]) {
                            if (cs.is_string()) {
                                std::string s = cs.get<std::string>();
                                if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) s = s.substr(2);
                                else if (!s.empty() && s[0] == '#') s = s.substr(1);
                                unsigned long argb = strtoul(s.c_str(), nullptr, 16);
                                unsigned int r = (argb >> 16) & 0xFF;
                                unsigned int g = (argb >> 8) & 0xFF;
                                unsigned int b = argb & 0xFF;
                                ed.colorArr.push_back((0xFFu << 24) | (b << 16) | (g << 8) | r);
                            }
                        }
                    }
                    if (v.contains("durations") && v["durations"].is_array()) {
                        for (const auto &d : v["durations"]) if (d.is_number()) ed.durArr.push_back(d.get<float>());
                    }
                    if (v.contains("intensities") && v["intensities"].is_array()) {
                        for (const auto &it : v["intensities"]) if (it.is_number()) ed.intArr.push_back(it.get<float>());
                    }
                } else if (v.is_number()) {
                    ed.target = v.get<int>();
                }
            }
            out.events.push_back(ed);
        }
    }

    std::string diffKey = difficulty;
    if (!jc.contains("notes") || !jc["notes"].contains(diffKey)) {
        if (difficulty == "nightmare" && jc["notes"].contains("erect")) diffKey = "erect";
        else if (jc["notes"].contains("hard")) diffKey = "hard";
        else if (jc["notes"].contains("normal")) diffKey = "normal";
        else if (jc["notes"].contains("easy")) diffKey = "easy";
    }

    if (jc.contains("notes") && jc["notes"].contains(diffKey) && jc["notes"][diffKey].is_array()) {
        for (auto &n : jc["notes"][diffKey]) {
            int rawLane = n.value("d", 0);
            NoteData nd;
            nd.time = n.value("t", 0.0f);
            nd.length = n.value("l", 0.0f);
            nd.isPlayer = (rawLane < 4);
            nd.lane = rawLane % 4;
            if (n.contains("k") && n["k"].is_string()) nd.kind = n["k"].get<std::string>();
            out.notes.push_back(nd);
        }
    }

    if (jc.contains("notes") && jc["notes"].contains("picospeaker") && jc["notes"]["picospeaker"].is_array()) {
        for (auto &n : jc["notes"]["picospeaker"]) {
            PicoShootEvent pe;
            pe.time = n.value("t", 0.0f);
            pe.dir  = n.value("d", 0);
            out.picoEvents.push_back(pe);
        }
        std::sort(out.picoEvents.begin(), out.picoEvents.end(), [](const PicoShootEvent &a, const PicoShootEvent &b) { return a.time < b.time; });
    }

    std::sort(out.notes.begin(), out.notes.end(), [](const NoteData &a, const NoteData &b) { return a.time < b.time; });
    std::sort(out.events.begin(), out.events.end(), [](const EventData &a, const EventData &b) { return a.time < b.time; });
    return !out.notes.empty();
}
