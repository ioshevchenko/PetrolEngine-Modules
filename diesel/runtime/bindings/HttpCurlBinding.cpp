#include "HttpCurlBinding.hpp"
#include "ScriptCallbackBinding.hpp"
#include "network/CurlRequestHandler.hpp"

using network::request::CurlRequestHandler;
using network::request::HttpCallback;

namespace scripting::bindings {
    static std::unordered_map<std::string, std::string> tableToHeaders(const sol::object &obj) {
        std::unordered_map<std::string, std::string> headers;

        if (obj.is<sol::table>()) {
            sol::table tbl = obj.as<sol::table>();

            for (auto &[k, v]: tbl) {
                if (k.is<std::string>() && v.is<std::string>()) {
                    headers[k.as<std::string>()] = v.as<std::string>();
                }
            }
        }
        return headers;
    }

    // The handler keeps a plain std::function that closes over a registry-owned handle, so a
    // pending request that outlives the Lua state drops an inert handle instead of a sol ref.
    static HttpCallback wrapCallback(const sol::object &obj, sol::this_state ts) {
        if (!obj.is<sol::function>()) {
            return nullptr;
        }
        auto handle = ownScriptCallback<void(bool, const std::string &)>(ts, obj);
        return [handle](bool success, std::string_view body) {
            handle(success, std::string(body));
        };
    }

    void registerHttpCurl(sol::state_view &lua) {
        lua.new_usertype<CurlRequestHandler>(
            "HttpCurl",
            sol::no_constructor,

            "http_request", [](CurlRequestHandler &self,
                               const std::string &url,
                               const sol::object &clbk,
                               const sol::object &hdrs,
                               sol::this_state ts) {
                self.httpRequest(url, wrapCallback(clbk, ts), tableToHeaders(hdrs));
            },

            "http_request_post", [](CurlRequestHandler &self,
                                    const std::string &url,
                                    const sol::object &clbk,
                                    const std::string &contentType,
                                    const std::string &body,
                                    size_t bodySize,
                                    const sol::object &hdrs,
                                    sol::this_state ts) {
                self.httpRequestPost(url, wrapCallback(clbk, ts), contentType, body, bodySize, tableToHeaders(hdrs));
            },

            "http_request_put", [](CurlRequestHandler &self,
                                   const std::string &url,
                                   const sol::object &clbk,
                                   const std::string &contentType,
                                   const std::string &body,
                                   size_t bodySize,
                                   const sol::object &hdrs,
                                   sol::this_state ts) {
                self.httpRequestPut(url, wrapCallback(clbk, ts), contentType, body, bodySize, tableToHeaders(hdrs));
            },
            "type_name", sol::var("HttpCurl")
        );

        lua["HttpCurl"] = std::make_shared<CurlRequestHandler>();
    }
}
