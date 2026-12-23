#pragma once

#include "ModManager.hpp"

class PreBootLauncher {
public:
    explicit PreBootLauncher(ModManager& modManager);

    // Mostra il launcher pre-boot e restituisce true quando l'utente avvia il gioco
    bool Run();

private:
    ModManager& modManager;
};