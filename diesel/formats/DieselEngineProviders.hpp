#ifndef PETROLENGINE_DIESELENGINEPROVIDERS_HPP
#define PETROLENGINE_DIESELENGINEPROVIDERS_HPP

namespace diesel {
    // Installs Diesel asset-format decoders into the neutral core seams (binary XML, animation
    // clips/assets/expressions, models, fonts, render templates, light intensities).
    // Idempotent; safe to call from startup hooks and runtime constructors.
    void registerDieselAssetDecoders();

    // Installs Diesel format parsers into the neutral Scene/provider seams.
    // Idempotent; call once before spawning/loading Diesel assets.
    void registerDieselEngineProviders();

    // Removes all Diesel callbacks/providers registered in the core engine before
    // unloading petrol_diesel.dll so no std::function vtables outlive the DLL.
    void unregisterDieselEngineProviders();
}

#endif
