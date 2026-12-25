#include "UtilityBinding.hpp"

#include "other/Utility.hpp"

namespace scripting::bindings {
    void registerUtility(sol::state_view &lua) {
        lua.new_usertype<other::Utility>(
            "Utility",
            sol::no_constructor,

            // AccelByte
            "get_current_client_id", &other::Utility::getCurrentClientId,
            "get_current_client_secret", &other::Utility::getCurrentClientSecret,
            "get_current_base_url", &other::Utility::getCurrentBaseUrl,
            "get_current_namespace", &other::Utility::getCurrentNamespace,
            "get_current_publisher_namespace", &other::Utility::getCurrentPublisherNamespace,
            "get_current_lambda_url", &other::Utility::getCurrentLambdaUrl,
            "get_telemetry_url", &other::Utility::getTelemetryUrl,
            "get_telemetry_namespace", &other::Utility::getTelemetryNamespace,

            // System info
            "get_os_version", &other::Utility::getOsVersion,
            "get_os_name", &other::Utility::getOsName,
            "get_os_acrhitecture", &other::Utility::getOsArchitecture, // опечатка PD2
            "get_cpu_vendor", &other::Utility::getCpuVendor,
            "get_cpu_model", &other::Utility::getCpuModel,
            "get_cpu_freq_ghz", &other::Utility::getCpuFreqGhz,
            "get_ram_gb", &other::Utility::getRamGb,
            "get_gpu_brand", &other::Utility::getGpuBrand,
            "get_gpu_model", &other::Utility::getGpuModel,
            "get_gpu_memory_gb", &other::Utility::getGpuMemoryGb,
            "get_current_timezone", &other::Utility::getCurrentTimezone,
            "get_current_language", &other::Utility::getCurrentLanguage,

            // Утилиты
            "generate_uuid", &other::Utility::generateUuid,
            "generate_token", &other::Utility::generateToken,
            "split_string", &other::Utility::splitString,
            "pack", [](sol::variadic_args) { return ""; },
            "unpack", [](sol::variadic_args) { return ""; },
            "get_steamticket", [](other::Utility &, sol::function cb) {
                if (cb.valid()) cb("");
            }
        );

        lua["Utility"] = std::make_unique<other::Utility>();
    }
}
