#include "test_main.hpp"

#ifdef PETROL_ENABLE_DIESEL
#include "diesel/formats/DieselAnimExpression.hpp"
#include "diesel/formats/DieselAnimationAssetDecoder.hpp"
#include "diesel/formats/DieselAnimationDecoder.hpp"
#include "diesel/formats/ScriptDataXml.hpp"
#endif
int main() {
#ifdef PETROL_ENABLE_DIESEL
    core::xml::registerBinaryXmlDecoder(core::xml::decodeScriptDataXml);
    diesel::registerDieselAnimExpressionCompiler();
    diesel::registerDieselAnimationAssetDecoders();
    diesel::registerDieselAnimationDecoder();
#endif
    int failed_cases = 0;
    for (auto& c : petroltest::registry()) {
        int before = petroltest::failures();
        std::printf("[ RUN  ] %s\n", c.name.c_str());
        c.fn();
        bool ok = petroltest::failures() == before;
        std::printf("[ %s ] %s\n", ok ? "PASS" : "FAIL", c.name.c_str());
        if (!ok) ++failed_cases;
    }
    std::printf("%d case(s) failed\n", failed_cases);
    return failed_cases == 0 ? 0 : 1;
}
