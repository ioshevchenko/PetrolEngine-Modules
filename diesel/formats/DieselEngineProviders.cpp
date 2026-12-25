#include "DieselEngineProviders.hpp"

#include <utility>

#include "DieselAnimExpression.hpp"
#include "DieselAnimationAssetDecoder.hpp"
#include "DieselAnimationDecoder.hpp"
#include "DieselMaterialConfig.hpp"
#include "DieselModelLoader.hpp"
#include "DieselPhysicsSettings.hpp"
#include "DieselShaderResolver.hpp"
#include "DieselXmlCompat.hpp"
#include "FontParser.hpp"
#include "LightIntensityDB.hpp"
#include "ScriptDataXml.hpp"
#include "animation/AnimationAssets.hpp"
#include "animation/AnimationExpression.hpp"
#include "animation/AnimationLoader.hpp"
#include "core/Timer/TimerManager.hpp"
#include "diesel/runtime/DieselTimers.hpp"
#include "diesel/world/DieselPhysicsMetadata.hpp"
#include "diesel/world/DieselWorldLoader.hpp"
#include "render/Font/FontLoader.hpp"
#include "render/LightIntensityTable.hpp"
#include "render/Model/ModelLoader.hpp"
#include "render/Shader/ShaderDesc.hpp"
#include "world/MaterialConfig.hpp"
#include "world/PhysicsTemplateSettings.hpp"
#include "world/SceneAssetLoader.hpp"

namespace diesel {
    void registerDieselAssetDecoders() {
        core::xml::registerBinaryXmlDecoder(core::xml::decodeScriptDataXml);
        registerDieselAnimExpressionCompiler();
        registerDieselAnimationAssetDecoders();
        registerDieselAnimationDecoder();
        registerDieselModelDecoder();
        registerDieselFontDecoder();
        registerDieselShaderResolver();
        registerDieselLightIntensityDecoder();
    }

    void registerDieselEngineProviders() {
        registerDieselAssetDecoders();
        registerDieselXmlTextRepair();
        diesel::timers::registerNamedTimers(*core::TimerManager::instance());
        core::setMaterialConfigParser([](uint64_t configPathHash) {
            return parseDieselMaterialConfig(configPathHash);
        });
        core::setPhysicsSettingsProvider([]() -> const core::PhysicsSettings& {
            return dieselPhysicsSettings();
        });
        diesel::physicsMetadata().installHooks();
        core::SceneAssetLoader loader;
        loader.id = "diesel";
        loader.priority = 100;
        loader.loadUnitAsset = &loadDieselUnitAsset;
        loader.loadSceneAsset = &loadDieselSceneAsset;
        loader.assetExists = &dieselUnitAssetExists;
        core::SceneAssetLoaderRegistry::instance().registerLoader(std::move(loader));
    }

    void unregisterDieselEngineProviders() {
        core::SceneAssetLoaderRegistry::instance().unregisterLoader("diesel");
        diesel::physicsMetadata().uninstallHooks();
        core::setPhysicsSettingsProvider({});
        core::setMaterialConfigParser({});
        unregisterDieselXmlTextRepair();
        render::registerExternalLightIntensityDecoder(nullptr);
        render::shader::unregisterShaderDescResolver("diesel");
        render::font::unregisterFontDecoder("diesel");
        render::model::unregisterModelDecoder("diesel");
        animation::unregisterAnimationDecoder("diesel");
        animation::registerAnimationAssetDecoders({});
        animation::AnimExpression::setCompiler(nullptr);
        core::xml::registerBinaryXmlDecoder(nullptr);
    }
}
