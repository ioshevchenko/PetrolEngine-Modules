#ifndef PETROLENGINE_CONFIGS_HPP
#define PETROLENGINE_CONFIGS_HPP

#include <string>

namespace core {
    struct ApplicationConfig {
        bool debug = false;
        bool editor = false;
        bool ewsEnabled = false;
        // Diesel's Context zero-inits this flag to false in its ctor and never sets it
        // true — so the original Application:production_build() returns false at runtime. That
        // matters because BootupState gates the intro videos on `not
        // production_build()`, i.e. a non-production build plays movies/intro_trailer
        // + movies/game_intro. Keep false to match the original (and play the intro).
        bool productionBuild = false;
        std::string basePath;
    };

    struct SystemInfoConfig {
        std::string platform = "WIN32";
        std::string distribution;
        std::string matchmaking;
        std::string matchmakingDistribution;
        std::string language = "english";
        bool isVr = false;
    };
}

#endif
