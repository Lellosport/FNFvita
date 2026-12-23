cat << 'EOF' > src/main.cpp
#include <psp2/kernel/processmgr.h>
#include <psp2/ctrl.h>
#include <psp2/power.h>
#include <vita2d.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_mixer.h>
#include <jansson.h>
#include <tinyxml2.h>
#include <cstdio>

// Riserviamo 192 MB di Heap per newlib (Audio, JSON, XML e strutture dati)
// Il resto della RAM e la CDRAM vengono usate direttamente da vita2d (GXM) per le texture
int _newlib_heap_size_user = 192 * 1024 * 1024;

int main(int argc, char *argv[]) {
    // 1. Imposta frequenze massime su PS Vita (CPU 444MHz, GPU 222MHz, Bus 222MHz)
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    // 2. Inizializza Input PS Vita
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    SceCtrlData pad;

    // 3. Inizializza Audio tramite SDL2_mixer (44.1kHz, Stereo, chunk 1024 per bassa latenza)
    bool audio_ok = false;
    if (SDL_Init(SDL_INIT_AUDIO) == 0) {
        if (Mix_OpenAudio(44100, MIX_DEFAULT_FORMAT, 2, 1024) == 0) {
            Mix_AllocateChannels(8);
            audio_ok = true;
        }
    }

    // 4. Inizializza Grafica Hardware 2D (vita2d) + Font di sistema
    vita2d_init();
    vita2d_set_clear_color(RGBA8(18, 18, 28, 255));
    vita2d_pgf *font = vita2d_load_default_pgf();

    // Test rapido in memoria di Jansson e TinyXML2
    json_t *test_json = json_pack("{s:i}", "bpm", 100);
    int test_bpm = json_integer_value(json_object_get(test_json, "bpm"));
    json_decref(test_json);

    tinyxml2::XMLDocument doc;
    bool xml_ok = (doc.Parse("<TextureAtlas imagePath='BOYFRIEND.png'/>") == tinyxml2::XML_SUCCESS);

    uint64_t last_tick = sceKernelGetProcessTimeWide();
    int frame_count = 0;
    float fps = 0.0f;

   #include "ModManager.hpp"
#include "PreBootLauncher.hpp"

ModManager g_modManager;

int main() {
    vita2d_init();
    vita2d_set_clear_color(RGBA8(0, 0, 0, 255));

    // 1. Inizializza la cartella mods/ e carica l'ultima scelta
    g_modManager.Init();

    // 2. Avvia il launcher a 2 tasti prima di caricare il gioco in RAM
    PreBootLauncher launcher(g_modManager);
    launcher.Run();

    // 3. Da qui in poi parte il caricamento normale del gioco,
    //    usando g_modManager.ResolveAssetPath(...) per ogni texture/audio/JSON
    //    e g_modManager.ListMergedFiles("data/weeks", ".json") per unire le week.
    ...
}

    // 5. Game Loop Principale (60 FPS sincronizzati con VSync OLED)
    while (true) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) {
            break;
        }

        // Calcolo FPS reali
        frame_count++;
        uint64_t now = sceKernelGetProcessTimeWide();
        if (now - last_tick >= 1000000) { // 1 secondo in microsecondi
            fps = frame_count * 1000000.0f / (float)(now - last_tick);
            frame_count = 0;
            last_tick = now;
        }

        vita2d_start_drawing();
        vita2d_clear_screen();

        vita2d_pgf_draw_text(font, 40, 60, RGBA8(0, 255, 200, 255), 1.5f, "Friday Night Funkin' - PS Vita Core");
        vita2d_pgf_draw_textf(font, 40, 110, RGBA8(255, 255, 255, 255), 1.0f, "FPS: %.1f | Target: 960x544 OLED | CPU: %d MHz", fps, scePowerGetArmClockFrequency());
        vita2d_pgf_draw_textf(font, 40, 145, RGBA8(180, 255, 180, 255), 1.0f, "Sottosistemi -> Audio SDL2_mixer: %s | JSON (BPM=%d) | XML: %s",
                              audio_ok ? "OK" : "ERRORE", test_bpm, xml_ok ? "OK" : "ERRORE");

        // Disegna un rettangolo di test per le 4 corsie (Strumline placeholder)
        for (int i = 0; i < 4; i++) {
            vita2d_draw_rectangle(520 + (i * 95), 60, 80, 80, RGBA8(120, 120, 140, 255));
        }

        vita2d_pgf_draw_text(font, 40, 500, RGBA8(255, 200, 0, 255), 1.0f, "Premi START per uscire");

        vita2d_end_drawing();
        vita2d_swap_buffers();
        sceDisplayWaitVblankStart();
    }

    // 6. Pulizia risorse in uscita
    vita2d_wait_rendering_done();
    vita2d_free_pgf(font);
    vita2d_fini();

    if (audio_ok) {
        Mix_CloseAudio();
        SDL_Quit();
    }

    sceKernelExitProcess(0);
    return 0;
}
EOF