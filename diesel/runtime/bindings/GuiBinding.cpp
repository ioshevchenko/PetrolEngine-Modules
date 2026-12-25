#include "GuiBinding.hpp"
#include <charconv>
#include "scripting/ScriptCallback.hpp"
#include "scripting/ScriptCallbackLua.hpp"
#include "core/Idstring.hpp"
#include "diesel/ui/BaseWidget.hpp"
#include "diesel/ui/PanelWidget.hpp"
#include "diesel/ui/TextWidget.hpp"
#include "diesel/ui/BitmapWidget.hpp"
#include "diesel/ui/RectWidget.hpp"
#include "diesel/ui/MultiBitmapWidget.hpp"
#include "diesel/ui/PolygonWidget.hpp"
#include "diesel/ui/PolylineWidget.hpp"
#include "diesel/ui/VideoWidget.hpp"
#include "diesel/ui/Workspace.hpp"
#include "diesel/ui/Gui.hpp"
#include "diesel/ui/Overlay.hpp"
#include "world/SceneNode.hpp"
#include "world/GameObject.hpp"
#include "world/Scene.hpp"
#include "core/Math/Vector3.hpp"
#include "core/Math/Quaternion.hpp"
#include "render/Camera.hpp"
#include "render/ScreenProjection.hpp"
#include "render/Font/FontManager.h"
#include "render/DDSParser.hpp"
#include "core/XmlReader.hpp"

#include <cmath>
#include <cstdio>
#include <functional>

#include "core/Manager/PackageManager.hpp"
#include "core/Math/Hash64.hpp"
#include "input/KeyboardController.hpp"

namespace scripting::bindings {

    static const char* const k_scriptTablesRegistryKey = "gui_script_tables";

    static sol::table getScriptRegistry(sol::state_view lua) {
        sol::object existing = lua.registry()[k_scriptTablesRegistryKey];
        if (existing.valid() && existing.get_type() == sol::type::table)
            return existing.as<sol::table>();
        sol::table t = lua.create_table();
        lua.registry()[k_scriptTablesRegistryKey] = t;
        return t;
    }

    static void setScriptTable(sol::state_view lua, ui::BaseWidget* w, sol::table t) {
        getScriptRegistry(lua)[sol::lightuserdata_value(w)] = t;
    }

    static sol::object getScriptTable(sol::state_view lua, ui::BaseWidget* w) {
        return getScriptRegistry(lua)[sol::lightuserdata_value(w)];
    }

    static core::Idstring buttonIndexToIdstring(int button) {
        switch (button) {
            case 8: return core::Idstring("mouse wheel up");
            case 9: return core::Idstring("mouse wheel down");
            default: return core::Idstring(std::to_string(button));
        }
    }
    // Resolve a Lua texture argument (string or Idstring) to its asset path.
    // Menu code hands bitmaps Idstrings, not strings: e.g.
    // MenuComponentManager:request_texture returns Idstring(texture) and
    // MenuNodeBaseGui:texture_done_clbk feeds it straight into panel:bitmap{}.
    // Treating only strings as textures silently dropped these, leaving the
    // bitmap textureless -> zero size ("Texture size error!:width0height0").
    static std::string textureArg(const sol::object& o) {
        if (o.is<core::Idstring>()) return o.as<core::Idstring>().s();
        if (o.is<std::string>())    return o.as<std::string>();
        return {};
    }

    // Diesel GUI blend_mode string -> renderer blend state.
    static render::BlendMode blendModeFrom(const std::string& s) {
        if (s == "add") return render::BlendMode::Add;
        if (s == "mul" || s == "mult" || s == "multiply") return render::BlendMode::Mul;
        return render::BlendMode::Normal;
    }

    using ui::BaseWidget;
    using ui::PanelWidget;
    using ui::TextWidget;
    using ui::BitmapWidget;
    using ui::RectWidget;
    using ui::MultiBitmapWidget;
    using ui::PolygonWidget;
    using ui::PolylineWidget;
    using ui::VideoWidget;
    using ui::gui::Workspace;
    using ui::gui::Gui;
    using ui::gui::Overlay;

    static sol::object pushWidget(sol::this_state ts, BaseWidget *w) {
        if (!w) return sol::nil;
        if (auto *t = dynamic_cast<TextWidget*>(w)) return sol::make_object(ts, t);
        // MultiBitmap derives from Bitmap, so it has to be tested first or a frame-animated
        // bitmap comes back to Lua as a plain Bitmap and loses play/goto_frame/frames.
        if (auto *mb = dynamic_cast<MultiBitmapWidget*>(w)) return sol::make_object(ts, mb);
        if (auto *b = dynamic_cast<BitmapWidget*>(w)) return sol::make_object(ts, b);
        if (auto *r = dynamic_cast<RectWidget*>(w)) return sol::make_object(ts, r);
        if (auto *pg = dynamic_cast<PolygonWidget*>(w)) return sol::make_object(ts, pg);
        if (auto *pl = dynamic_cast<PolylineWidget*>(w)) return sol::make_object(ts, pl);
        if (auto *v = dynamic_cast<VideoWidget*>(w)) return sol::make_object(ts, v);
        if (auto *p = dynamic_cast<PanelWidget*>(w)) return sol::make_object(ts, p);
        return sol::make_object(ts, w);
    }

    static sol::object pushWidget(sol::this_state ts, std::shared_ptr<BaseWidget> w) {
        if (!w) return sol::nil;
        if (auto t = std::dynamic_pointer_cast<TextWidget>(w)) return sol::make_object(ts, t);
        if (auto mb = std::dynamic_pointer_cast<MultiBitmapWidget>(w)) return sol::make_object(ts, mb);
        if (auto b = std::dynamic_pointer_cast<BitmapWidget>(w)) return sol::make_object(ts, b);
        if (auto r = std::dynamic_pointer_cast<RectWidget>(w)) return sol::make_object(ts, r);
        if (auto pg = std::dynamic_pointer_cast<PolygonWidget>(w)) return sol::make_object(ts, pg);
        if (auto pl = std::dynamic_pointer_cast<PolylineWidget>(w)) return sol::make_object(ts, pl);
        if (auto v = std::dynamic_pointer_cast<VideoWidget>(w)) return sol::make_object(ts, v);
        if (auto p = std::dynamic_pointer_cast<PanelWidget>(w)) return sol::make_object(ts, p);
        return sol::make_object(ts, w);
    }

    // A resume returned an error (threw, or coroutine.resume returned false). Logs and
    // reports failure so the caller can drop the animation. Returns true on success.
    static bool animResumeOk(sol::protected_function_result &result, sol::object co = sol::nil) {
        auto tb = [&](const char *msg) {
            // Print the coroutine's own stack (debug.traceback(thread)) so animate errors point at
            // the real Lua line/call, not just the top-level message.
            if (co.valid()) {
                sol::state_view l(co.lua_state());
                sol::protected_function trace = l["debug"]["traceback"];
                if (trace.valid()) {
                    auto r = trace(co, msg);
                    if (r.valid()) { std::printf("[animate] %s\n", r.get<std::string>().c_str()); return; }
                }
            }
            std::printf("[animate] coroutine runtime error: %s\n", msg);
        };
        if (!result.valid()) {
            sol::error e = result;
            std::printf("[animate] resume threw: %s\n", e.what());
            return false;
        }
        bool ok = result.get<bool>(0);
        if (!ok) {
            tb(result.get<std::string>(1).c_str());
            return false;
        }
        return true;
    }

    // Main Lua thread, cached at registerGui time. Animations must bind their
    // persistent coroutine references to the main thread rather than to the
    // `sol::this_state` of whatever (possibly a transient Lua coroutine) called
    // animate(): under LuaJIT a sol reference stores the lua_State it was made on,
    // and if that was a coroutine thread that later finishes and is collected, the
    // stored pointer dangles and the next resume crashes in lua_rawgeti. The
    // registry is shared across threads, so re-binding to the main thread is safe.
    static lua_State *s_guiMainLua = nullptr;

    void clearGuiBindingState() {
        s_guiMainLua = nullptr;
    }

    // Widget callbacks are stored by BaseWidget as plain std::function so the ui module stays
    // sol-free. Each Lua function is wrapped into a registry-owned handle; the std::function
    // the widget keeps captures only the handle. A widget destroyed after the state is gone
    // therefore drops an inert handle instead of unref'ing a dead lua_State.
    static scripting::ScriptCallbackRegistry *guiCallbackRegistry(sol::this_state ts) {
        return scripting::callbackRegistry(ts.L);
    }

    static std::function<void(BaseWidget *)> makeWidgetVoidFn(sol::this_state ts,
                                                              sol::protected_function fn) {
        auto *registry = guiCallbackRegistry(ts);
        if (!registry) return nullptr;
        auto handle = registry->own<void(BaseWidget *)>(
            [fn = std::move(fn)](BaseWidget *w) { fn(w); });
        return [handle](BaseWidget *w) { handle(w); };
    }

    static std::function<void(BaseWidget *, float, float)> makeWidgetMoveFn(sol::this_state ts,
                                                                            sol::protected_function fn) {
        auto *registry = guiCallbackRegistry(ts);
        if (!registry) return nullptr;
        auto handle = registry->own<void(BaseWidget *, float, float)>(
            [fn = std::move(fn)](BaseWidget *w, float x, float y) { fn(w, x, y); });
        return [handle](BaseWidget *w, float x, float y) { handle(w, x, y); };
    }

    static std::function<void(BaseWidget *, int, float, float)>
    makeWidgetButtonFn(sol::this_state ts, sol::protected_function fn) {
        auto *registry = guiCallbackRegistry(ts);
        if (!registry) return nullptr;
        auto handle = registry->own<void(BaseWidget *, int, float, float)>(
            [fn = std::move(fn)](BaseWidget *w, int button, float x, float y) {
                fn(w, buttonIndexToIdstring(button), x, y);
            });
        return [handle](BaseWidget *w, int button, float x, float y) { handle(w, button, x, y); };
    }

    static std::function<void(BaseWidget *, uint64_t)> makeWidgetKeyFn(sol::this_state ts,
                                                                       sol::protected_function fn) {
        auto *registry = guiCallbackRegistry(ts);
        if (!registry) return nullptr;
        auto handle = registry->own<void(BaseWidget *, uint64_t)>(
            [fn = std::move(fn)](BaseWidget *w, uint64_t key) { fn(w, core::Idstring(key)); });
        return [handle](BaseWidget *w, uint64_t key) { handle(w, key); };
    }

    static std::function<void(BaseWidget *, const std::string &)>
    makeWidgetTextFn(sol::this_state ts, sol::protected_function fn) {
        auto *registry = guiCallbackRegistry(ts);
        if (!registry) return nullptr;
        auto handle = registry->own<void(BaseWidget *, const std::string &)>(
            [fn = std::move(fn)](BaseWidget *w, const std::string &text) { fn(w, text); });
        return [handle](BaseWidget *w, const std::string &text) { handle(w, text); };
    }

    // panel:animate(func, ...) — run func as a coroutine that drives the widget over
    // several frames. func gets (widget, ...) on its first resume and runs until its
    // first coroutine.yield(); thereafter the engine resumes it once per frame, and each
    // yield returns the frame dt (this is what the Lua over()/wait() helpers expect).
    // The coroutine is registered as a per-frame animation on the widget, so it is
    // pumped by Gui::update and dies with the widget.
    static void gAnimate(BaseWidget &g, sol::this_state ts, sol::variadic_args va) {
        if (va.size() == 0) return;
        sol::object first = va[0];
        if (first.get_type() != sol::type::function) return;

        // Bind the coroutine + helpers to the main thread (see s_guiMainLua note),
        // so the animation ticker survives the death of any calling coroutine. The
        // registry is shared, so refs created on `ts` resolve fine on the main thread.
        lua_State *mainL = s_guiMainLua ? s_guiMainLua : static_cast<lua_State *>(ts);
        sol::state_view lua(mainL);
        sol::table co_lib = lua["coroutine"];
        sol::protected_function co_create = co_lib["create"];
        sol::protected_function co_resume = co_lib["resume"];
        sol::protected_function co_status = co_lib["status"];

        auto created = co_create(first);
        if (!created.valid()) {
            sol::error e = created;
            std::printf("[animate] coroutine.create failed: %s\n", e.what());
            return;
        }
        sol::object co = created;

        std::vector<sol::object> args;
        args.reserve(va.size());
        args.push_back(pushWidget(ts, &g));
        for (std::size_t i = 1; i < va.size(); ++i) {
            args.push_back(sol::object(va[i]));
        }

        // First resume: run func(widget, ...) up to its first yield (initial setup).
        auto first_r = co_resume(co, sol::as_args(args));
        if (!animResumeOk(first_r, co)) return;
        if (co_status(co).get<std::string>() != "suspended")
            return; // completed without yielding — nothing to schedule.

        // Register the remaining frames. Returns true while the coroutine is suspended
        // (keep ticking), false once it finishes or errors (drop it). The ticker's script
        // references live in the callback registry, not in the widget.
        auto *registry = scripting::callbackRegistry(mainL);
        if (!registry) {
            std::printf("[animate] no ScriptCallbackRegistry on the main Lua state; "
                        "animation dropped\n");
            return;
        }
        auto tick = registry->own<bool(float)>(
            [co, co_resume, co_status](float dt) -> bool {
                auto r = co_resume(co, dt);
                if (!animResumeOk(r, co)) return false;
                return co_status(co).get<std::string>() == "suspended";
            });
        g.addAnimation([tick](float dt) -> bool { return tick(dt); });
    }

    static core::Color colorFromLua(const sol::object &obj) {
        if (obj.get_type() == sol::type::table) {
            sol::table t = obj.as<sol::table>();
            return core::Color(
                t.get_or("r", 1.f),
                t.get_or("g", 1.f),
                t.get_or("b", 1.f),
                t.get_or("a", 1.f));
        }
        if (obj.is<core::Color>()) return obj.as<core::Color>();
        return core::Color(1.f, 1.f, 1.f, 1.f);
    }

    static void applyBaseParams(BaseWidget *node, const sol::table &params) {
        if (!node) return;

        float x = params.get_or("x", 0.f);
        float y = params.get_or("y", 0.f);
        float w = params.get_or("w", params.get_or("width", node->width()));
        float h = params.get_or("h", params.get_or("height", node->height()));
        node->setShape(x, y, w, h);

        sol::object colorObj = params["color"];
        if (colorObj.valid()) node->setColor(colorFromLua(colorObj));

        sol::object visibleObj = params["visible"];
        if (visibleObj.valid() && visibleObj.get_type() == sol::type::boolean)
            node->setVisible(visibleObj.as<bool>());

        sol::object alphaObj = params["alpha"];
        if (alphaObj.valid() && alphaObj.get_type() == sol::type::number)
            node->setAlpha(alphaObj.as<float>());

        sol::object layerObj = params["layer"];
        if (layerObj.valid() && layerObj.get_type() == sol::type::number)
            node->setLayer(layerObj.as<int>());

        sol::object nameObj = params["name"];
        if (nameObj.valid() && nameObj.get_type() == sol::type::string)
            node->setName(nameObj.as<std::string>());

        sol::object rotationObj = params["rotation"];
        if (rotationObj.valid() && rotationObj.get_type() == sol::type::number) {
            float deg = rotationObj.as<float>();
            node->setRotation(core::math::Quaternion({0, 0, 1}, deg * 3.14159265f / 180.f));
            node->setRotationDeg(deg);
        }

        sol::object renderTemplateObj = params["render_template"];
        if (renderTemplateObj.valid() && renderTemplateObj.get_type() == sol::type::string)
            node->setRenderTemplate(renderTemplateObj.as<std::string>());

        // "align"/"vertical" are TEXT alignment within the box (Diesel) and "halign"/"valign"
        // are the object's anchor within its parent. They were both routed to m_halign/m_valign,
        // which also drive the parent-resize re-anchor in setW/setH — so a text using
        // vertical="center" (e.g. CrimeNet markers) got dragged when its panel resized. Keep
        // text alignment off the anchor: align/vertical on a TextWidget set the text alignment
        // only (horizontal already via applyTextParams); halign/valign stay the anchor. Non-text
        // widgets keep the old behaviour (align/vertical fall through to the anchor).
        auto parseHAlign = [&](const char *key, bool anchor) {
            sol::object obj = params[key];
            if (!obj.valid() || obj.get_type() != sol::type::string) return;
            auto a = obj.as<std::string>();
            if (a == "grow") { node->setLayoutGrowH(true); return; }
            if (a == "scale") { node->setScaleH(true); return; }
            if (!anchor && dynamic_cast<TextWidget *>(node)) return; // text h-align handled by applyTextParams
            node->setHAlign(a == "center" ? ui::HAlign::Center : a == "right" ? ui::HAlign::Right : ui::HAlign::Left);
        };
        parseHAlign("align", false);
        parseHAlign("halign", true);

        auto parseVAlign = [&](const char *key, bool anchor) {
            sol::object obj = params[key];
            if (!obj.valid() || obj.get_type() != sol::type::string) return;
            auto v = obj.as<std::string>();
            if (v == "grow") { node->setLayoutGrowV(true); return; }
            if (v == "scale") { node->setScaleV(true); return; }
            const ui::VAlign va = v == "center" ? ui::VAlign::Center : v == "bottom" ? ui::VAlign::Bottom : ui::VAlign::Top;
            if (!anchor) {
                if (auto *tw = dynamic_cast<TextWidget *>(node)) { tw->setTextVAlign(va); return; }
            }
            node->setVAlign(va);
        };
        parseVAlign("vertical", false);
        parseVAlign("valign", true);
    }

    static std::string luaToString(lua_State *L, const sol::object &obj) {
        sol::stack::push(L, obj);
        luaL_tolstring(L, -1, nullptr);
        std::string s = lua_tostring(L, -1);
        lua_pop(L, 2);
        return s;
    }

    static void applyTextParams(TextWidget *node, const sol::table &params) {
        sol::object fontSizeObj = params["font_size"];
        int fontSize = node->fontSize();
        if (fontSizeObj.valid() && fontSizeObj.get_type() == sol::type::number) {
            double v = fontSizeObj.as<double>();
            if (std::isfinite(v)) fontSize = static_cast<int>(v);
        }
        node->setFontSize(fontSize);

        sol::object fontObj = params["font"];
        if (fontObj.valid() && fontObj.get_type() == sol::type::string) {
            std::string fontName = fontObj.as<std::string>();
            auto *f = render::font::FontManager::instance()->getFont(fontName, fontSize);
            node->setFont(f);
        }

        sol::object textObj = params["text"];
        if (textObj.valid() && textObj.get_type() == sol::type::string) {
            node->setText(textObj.as<std::string>());
        } else if (textObj.valid() && textObj.get_type() == sol::type::number) {
            node->setText(luaToString(params.lua_state(), textObj));
        } else {
            sol::object textIdObj = params["text_id"];
            if (textIdObj.valid() && textIdObj.get_type() == sol::type::string) {
                std::string text_id = textIdObj.as<std::string>();
                sol::state_view l(params.lua_state());
                sol::table mgrs = l.get_or<sol::table>("managers", sol::nil);
                if (mgrs.valid()) {
                    sol::object loc = mgrs["localization"];
                    if (loc.valid() && loc.get_type() == sol::type::table) {
                        sol::protected_function fn = loc.as<sol::table>()["text"];
                        if (fn.valid()) {
                            auto r = fn(loc, text_id);
                            if (r.valid())
                                text_id = r.get<std::string>();
                        }
                    }
                }
                node->setText(text_id);
            }
        }

        auto parseBoolish = [&](const char *key) -> bool {
            sol::object obj = params[key];
            if (!obj.valid()) return false;
            if (obj.get_type() == sol::type::boolean) return obj.as<bool>();
            if (obj.get_type() == sol::type::string) return obj.as<std::string>() == "true";
            return false;
        };
        // word_wrap is honored only when passed as a genuine boolean. PAYDAY's button
        // widgets (textboxgui/buttonboxgui) pass the *string* "true", which Diesel does
        // not treat as enabling wrap — those buttons must stay single-line so their
        // fixed-height row layout (set_bottom(i * h)) doesn't overlap. Real wrapping
        // text (item descriptions, dialog body) passes the boolean true.
        auto parseStrictBool = [&](const char *key) -> bool {
            sol::object obj = params[key];
            return obj.valid() && obj.get_type() == sol::type::boolean && obj.as<bool>();
        };
        if (params["wrap"].valid()) node->setWrap(parseStrictBool("wrap"));
        if (params["word_wrap"].valid()) node->setWordWrap(parseStrictBool("word_wrap"));

        sol::object alignObj = params["align"];
        if (alignObj.valid() && alignObj.get_type() == sol::type::string) {
            std::string a = alignObj.as<std::string>();
            if (a == "center") node->setTextAlign(ui::TextAlign::Center);
            else if (a == "right") node->setTextAlign(ui::TextAlign::Right);
            else if (a == "justified") node->setTextAlign(ui::TextAlign::Justified);
            else node->setTextAlign(ui::TextAlign::Left);
        }

        sol::object vertObj = params["vertical"];
        if (vertObj.valid() && vertObj.get_type() == sol::type::string) {
            std::string v = vertObj.as<std::string>();
            node->setVertical(v == "top_bottom" || v == "top" || v == "true");
        }

        sol::object dirObj = params["direction"];
        if (dirObj.valid() && dirObj.get_type() == sol::type::string)
            node->setDirection(dirObj.as<std::string>());

        sol::object kernObj = params["kern"];
        if (kernObj.valid() && kernObj.get_type() == sol::type::number)
            node->setKern(kernObj.as<float>());

        if (params["monospace"].valid())
            node->setMonospace(parseBoolish("monospace"));

        sol::object fontScaleObj = params["font_scale"];
        if (fontScaleObj.valid() && fontScaleObj.get_type() == sol::type::number && node->font()) {
            float s = fontScaleObj.as<float>();
            float rawSize = (node->font()->getBase() > 0) ? static_cast<float>(node->font()->getBase())
                                                           : static_cast<float>(node->font()->getLineHeight());
            node->setFontSize(static_cast<int>(rawSize * s));
        }
    }

    static void resolveBitmapSize(BitmapWidget *node) {
        if (node->texture().empty()) return;

        // Cache the texture's true source size on the widget once per assignment, so
        // texture_width()/texture_height() report the texture even after the widget is
        // resized — menu fit code (playerinventorygui, crewmanagement) reads them after
        // calling set_size. Without it texture_width returns the display rect and the
        // aspect math collapses (icon mis-scaled / cropped).
        if (node->textureSourceWidth() == 0.f) {
            auto *pm = core::manager::PackageManager::instance();
            const auto hash = core::math::Hash64::hashString(node->texture(), 0);
            const auto ext = core::math::Hash64::hashString("texture", 0);
            if (const auto bytes = pm->read(hash, ext))
                if (const auto dds = render::parseDDS(*bytes))
                    node->setTextureSourceSize(static_cast<float>(dds->width),
                                               static_cast<float>(dds->height));
        }

        const bool needW = node->width() == 0;
        const bool needH = node->height() == 0;
        if (!needW && !needH) return;

        // An explicit sub-rect drives the default size before the full texture does.
        const auto tr = node->textureRect();
        if (tr.w != 0 || tr.h != 0) {
            if (needW) node->setW(tr.w);
            if (needH) node->setH(tr.h);
            return;
        }

        if (node->textureSourceWidth() > 0.f) {
            if (needW) node->setW(node->textureSourceWidth());
            if (needH) node->setH(node->textureSourceHeight());
        }
    }

    static void applyBitmapParams(BitmapWidget *node, const sol::table &params) {
        sol::object texObj = params["texture"];
        if (texObj.valid()) {
            std::string tex = textureArg(texObj);
            if (!tex.empty()) node->setTexture(tex);
        }

        sol::object textureRectObj = params["texture_rect"];
        if (textureRectObj.valid() && textureRectObj.get_type() == sol::type::table) {
            sol::table tr = textureRectObj.as<sol::table>();
            node->setTextureRect({tr[1], tr[2], tr[3], tr[4]});
        }

        sol::object wrapObj = params["wrap_mode"];
        if (wrapObj.valid()) {
            if (wrapObj.get_type() == sol::type::string)
                node->setWrapMode(wrapObj.as<std::string>() == "wrap");
            else if (wrapObj.get_type() == sol::type::boolean)
                node->setWrapMode(wrapObj.as<bool>());
        }

        sol::object blendObj = params["blend_mode"];
        if (blendObj.valid() && blendObj.get_type() == sol::type::string)
            node->setBlendMode(blendModeFrom(blendObj.as<std::string>()));

        resolveBitmapSize(node);
    }

    static void applyRectParams(RectWidget *node, const sol::table &params) {
        sol::object gradientObj = params["gradient_points"];
        if (gradientObj.valid() && gradientObj.get_type() == sol::type::table) {
            std::vector<std::pair<float, core::Color> > result;
            gradientObj.push();
            for (int i = 1;; i += 2) {
                lua_pushinteger(params.lua_state(), i);
                lua_gettable(params.lua_state(), -2);
                auto *L = params.lua_state();
                bool isNum = lua_isnumber(L, -1) != 0;
                float pos = isNum ? static_cast<float>(lua_tonumber(L, -1)) : -1.0f;
                lua_pop(L, 1);
                if (pos < 0.0f) break;

                lua_pushinteger(L, i + 1);
                lua_gettable(L, -2);
                core::Color c = colorFromLua(sol::stack_object(L, -1));
                lua_pop(L, 1);

                result.emplace_back(pos, c);
            }
            lua_pop(params.lua_state(), 1);
            node->setGradientPoints(result);
        }
    }

    // Non-throwing numeric attribute parsing. std::stof/std::stoi throw on non-numeric input
    // (empty/"true"/expressions), which — even though caught — trips first-chance exception
    // breakpoints and is slow. std::from_chars never throws: it reports failure via errc.
    static float parseFloatAttr(const core::xml::XmlNode& node, const std::string& key, float def) {
        auto val = node.attributeOpt(key);
        if (!val || val->empty()) return def;
        float out{};
        auto [p, ec] = std::from_chars(val->data(), val->data() + val->size(), out);
        return ec == std::errc{} ? out : def;
    }

    static int parseIntAttr(const core::xml::XmlNode& node, const std::string& key, int def) {
        auto val = node.attributeOpt(key);
        if (!val || val->empty()) return def;
        int out{};
        auto [p, ec] = std::from_chars(val->data(), val->data() + val->size(), out);
        return ec == std::errc{} ? out : def;
    }

    static bool parseBoolAttr(const core::xml::XmlNode& node, const std::string& key, bool def) {
        auto val = node.attributeOpt(key);
        if (!val) return def;
        return *val == "true";
    }

    // anchor=true for halign/valign (object anchor in parent); anchor=false for align/vertical
    // (TEXT alignment within the box). See applyBaseParams' parse*Align for the rationale —
    // text alignment must not feed the anchor or a parent resize re-anchors the text.
    static void applyHAlign(BaseWidget* w, const std::string& a, bool anchor) {
        if (a == "grow") { w->setLayoutGrowH(true); return; }
        if (a == "scale") { w->setScaleH(true); return; }
        if (!anchor) {
            if (auto* tw = dynamic_cast<TextWidget*>(w)) {
                tw->setTextAlign(a == "center" ? ui::TextAlign::Center : a == "right" ? ui::TextAlign::Right
                                 : a == "justified" ? ui::TextAlign::Justified : ui::TextAlign::Left);
                return;
            }
        }
        if (a == "center") w->setHAlign(ui::HAlign::Center);
        else if (a == "right") w->setHAlign(ui::HAlign::Right);
    }

    static void applyVAlign(BaseWidget* w, const std::string& v, bool anchor) {
        if (v == "grow") { w->setLayoutGrowV(true); return; }
        if (v == "scale") { w->setScaleV(true); return; }
        const ui::VAlign va = v == "center" ? ui::VAlign::Center : v == "bottom" ? ui::VAlign::Bottom : ui::VAlign::Top;
        if (!anchor) {
            if (auto* tw = dynamic_cast<TextWidget*>(w)) { tw->setTextVAlign(va); return; }
        }
        if (v == "center") w->setVAlign(ui::VAlign::Center);
        else if (v == "bottom") w->setVAlign(ui::VAlign::Bottom);
    }

    static core::Color evalColorAttr(sol::state_view& lua, const std::string& expr) {
        auto r = lua.safe_script("return " + expr, sol::script_pass_on_error);
        if (r.valid()) {
            sol::object obj = r;
            if (obj.is<core::Color>()) return obj.as<core::Color>();
        }
        return core::Color(1.f, 1.f, 1.f, 1.f);
    }

    static void applyXmlBaseAttrs(BaseWidget* w, const core::xml::XmlNode& node,
                                  sol::state_view* lua = nullptr) {
        w->setX(parseFloatAttr(node, "x", w->x()));
        w->setY(parseFloatAttr(node, "y", w->y()));
        if (node.hasAttribute("w")) w->setW(parseFloatAttr(node, "w", w->width()));
        if (node.hasAttribute("h")) w->setH(parseFloatAttr(node, "h", w->height()));
        if (node.hasAttribute("layer")) w->setLayer(parseIntAttr(node, "layer", 0));
        if (node.hasAttribute("visible")) w->setVisible(parseBoolAttr(node, "visible", true));
        if (node.hasAttribute("alpha")) w->setAlpha(parseFloatAttr(node, "alpha", 1.f));

        auto nameS = node.attributeOpt("name_s");
        if (nameS) w->setName(*nameS);
        else {
            auto name = node.attributeOpt("name");
            if (name) w->setName(*name);
        }

        auto rt = node.attributeOpt("render_template_s");
        if (rt) w->setRenderTemplate(*rt);

        auto halignS = node.attributeOpt("halign_s");
        if (halignS) applyHAlign(w, *halignS, true);
        auto alignS = node.attributeOpt("align_s");
        if (alignS) applyHAlign(w, *alignS, false);

        auto valignS = node.attributeOpt("valign_s");
        if (valignS) applyVAlign(w, *valignS, true);
        auto vertS = node.attributeOpt("vertical_s");
        if (vertS) applyVAlign(w, *vertS, false);

        if (node.hasAttribute("rotation")) {
            float deg = parseFloatAttr(node, "rotation", 0.f);
            w->setRotation(core::math::Quaternion({0, 0, 1}, deg * 3.14159265f / 180.f));
            w->setRotationDeg(deg);
        }

        if (lua) {
            auto colorExpr = node.attributeOpt("color");
            if (colorExpr) w->setColor(evalColorAttr(*lua, *colorExpr));
        }
    }

    // A gui object declared in a .gui with no w/h spans its parent — the same default the
    // panel:text{} / rect{} / panel{} factories already apply, and the one the game's own
    // scripts assume. TimerGui, for instance, centres the drill readout with
    // `working_text:set_center_x(parent:w() / 2)`: with a zero-width text that puts the
    // box's LEFT edge on the panel's midline, so the readout started halfway across the
    // screen and ran off the edge. Bitmaps are deliberately excluded — they default to
    // their texture's size (resolveBitmapSize), which is what Diesel does for them.
    static void sizeToParent(BaseWidget* w, const BaseWidget* parent) {
        if (parent) w->setShape(0.f, 0.f, parent->width(), parent->height());
    }

    static std::shared_ptr<BaseWidget> createWidgetFromXml(const core::xml::XmlNode& node,
                                                            BaseWidget* parent,
                                                            sol::state_view& lua) {
        std::string tag = node.name();

        if (tag == "bitmap") {
            auto bmp = std::make_shared<BitmapWidget>();
            applyXmlBaseAttrs(bmp.get(), node, &lua);
            auto tex = node.attributeOpt("texture_s");
            if (tex) bmp->setTexture(*tex);
            auto wm = node.attributeOpt("wrap_mode_s");
            if (wm && *wm == "wrap") bmp->setWrapMode(true);

            auto texRect = node.attributeOpt("texture_rect");
            if (texRect) {
                auto r = lua.safe_script("return " + *texRect, sol::script_pass_on_error);
                if (r.valid() && r.get_type() == sol::type::table) {
                    sol::table t = r;
                    bmp->setTextureRect({t[1], t[2], t[3], t[4]});
                }
            }

            resolveBitmapSize(bmp.get());
            parent->addChild(bmp);
            return bmp;
        }

        if (tag == "text") {
            auto txt = std::make_shared<TextWidget>();
            sizeToParent(txt.get(), parent);
            applyXmlBaseAttrs(txt.get(), node, &lua);

            int fontSize = parseIntAttr(node, "font_size", 24);
            txt->setFontSize(fontSize);

            auto fontName = node.attributeOpt("font_s");
            if (!fontName) fontName = node.attributeOpt("font");
            if (fontName) {
                auto* f = render::font::FontManager::instance()->getFont(*fontName, fontSize);
                if (f) txt->setFont(f);
            }

            auto textVal = node.attributeOpt("text_s");
            if (textVal) {
                txt->setText(*textVal);
            } else {
                auto textExpr = node.attributeOpt("text");
                if (textExpr) {
                    auto r = lua.safe_script("return " + *textExpr, sol::script_pass_on_error);
                    if (r.valid()) txt->setText(r.get<std::string>());
                    else txt->setText(*textExpr);
                } else {
                    auto textId = node.attributeOpt("text_id_s");
                    if (textId) {
                        sol::table mgrs = lua.get_or<sol::table>("managers", sol::nil);
                        if (mgrs.valid()) {
                            sol::object loc = mgrs["localization"];
                            if (loc.valid() && loc.get_type() == sol::type::table) {
                                sol::protected_function fn = loc.as<sol::table>()["text"];
                                if (fn.valid()) {
                                    auto lr = fn(loc, *textId);
                                    if (lr.valid()) txt->setText(lr.get<std::string>());
                                }
                            }
                        }
                    }
                }
            }

            if (parseBoolAttr(node, "wrap", false)) txt->setWrap(true);
            if (parseBoolAttr(node, "word_wrap", false)) txt->setWordWrap(true);

            auto alignStr = node.attributeOpt("align_s");
            if (alignStr) {
                if (*alignStr == "center") txt->setTextAlign(ui::TextAlign::Center);
                else if (*alignStr == "right") txt->setTextAlign(ui::TextAlign::Right);
                else txt->setTextAlign(ui::TextAlign::Left);
            }

            auto vertStr = node.attributeOpt("vertical_s");
            if (vertStr) {
                if (*vertStr == "center") txt->setVAlign(ui::VAlign::Center);
                else if (*vertStr == "bottom") txt->setVAlign(ui::VAlign::Bottom);
            }

            parent->addChild(txt);
            return txt;
        }

        if (tag == "rect") {
            auto rect = std::make_shared<RectWidget>();
            sizeToParent(rect.get(), parent);
            applyXmlBaseAttrs(rect.get(), node, &lua);
            parent->addChild(rect);
            return rect;
        }

        if (tag == "panel") {
            auto panel = std::make_shared<PanelWidget>();
            sizeToParent(panel.get(), parent);
            applyXmlBaseAttrs(panel.get(), node, &lua);
            parent->addChild(panel);
            return panel;
        }

        return nullptr;
    }

    static std::shared_ptr<PanelWidget> loadGuiFile(const core::Idstring& id,
                                                      BaseWidget& parent,
                                                      sol::state_view lua) {
        auto* pm = core::manager::PackageManager::instance();
        if (!pm) return nullptr;

        uint64_t pathHash = id.raw_hash();
        uint64_t extHash = core::math::Hash64::hashString("gui", 0);

        auto data = pm->read(pathHash, extHash);
        if (!data || data->empty()) {
            std::printf("[gui] failed to read gui file\n");
            return nullptr;
        }

        auto reader = core::xml::createXmlReader();
        if (!reader->loadBuffer(*data)) {
            std::printf("[gui] failed to parse gui XML: %s\n", reader->error().c_str());
            return nullptr;
        }

        core::xml::XmlNode root = reader->root();
        if (!root.valid() || root.name() != "gui") {
            std::printf("[gui] root element is not <gui>\n");
            return nullptr;
        }

        auto resultPanel = std::make_shared<PanelWidget>();
        parent.addChild(resultPanel);

        sol::table scriptTable = lua.create_table();

        core::xml::XmlNode panelNode;
        std::string scriptCode;

        for (auto child : root) {
            std::string childName = child.name();
            if (childName == "panel") {
                panelNode = child;
            } else if (childName == "script") {
                scriptCode = child.text();
            }
        }

        if (panelNode.valid()) {
            // A <gui> root <panel> with no explicit w/h fills its parent (the workspace
            // panel), matching Diesel. Scripts depend on it — e.g. savefile_manager anchors
            // the "Saving..." indicator via indicator:set_bottom(gui_text:parent():h());
            // a zero-height root left it pinned to the top instead of the bottom corner.
            resultPanel->setShape(0, 0, parent.width(), parent.height());
            applyXmlBaseAttrs(resultPanel.get(), panelNode, &lua);

            if (!resultPanel->name().empty()) {
                scriptTable[resultPanel->name()] = pushWidget(sol::this_state{lua.lua_state()}, resultPanel);
            }

            // Recursive: a <panel> in a .gui carries its own children, and every NAMED
            // object at any depth belongs in the script table (Diesel's gui:script() hands
            // back all of them). Only the top level used to be walked, so anything nested
            // inside a sub-panel was created empty and never reached the script.
            std::function<void(const core::xml::XmlNode&, BaseWidget*)> build =
                [&](const core::xml::XmlNode& parentNode, BaseWidget* parentWidget) {
                    for (auto elem : parentNode) {
                        auto widget = createWidgetFromXml(elem, parentWidget, lua);
                        if (!widget) continue;
                        if (!widget->name().empty())
                            scriptTable[widget->name()] =
                                pushWidget(sol::this_state{lua.lua_state()}, widget);
                        if (std::string(elem.name()) == "panel")
                            build(elem, widget.get());
                    }
                };
            build(panelNode, resultPanel.get());
        }

        if (!scriptCode.empty()) {
            sol::environment env(lua, sol::create, lua.globals());

            for (auto& [key, val] : scriptTable) {
                if (key.get_type() == sol::type::string) {
                    env[key.as<std::string>()] = val;
                }
            }

            auto result = lua.safe_script(scriptCode, env, sol::script_pass_on_error);
            if (!result.valid()) {
                sol::error err = result;
                std::printf("[gui] script error: %s\n", err.what());
            } else {
                for (auto& [key, val] : env) {
                    if (key.get_type() == sol::type::string) {
                        std::string k = key.as<std::string>();
                        if (k != "_G" && k != "_ENV") {
                            scriptTable[k] = val;
                        }
                    }
                }
            }
        }

        auto noop = [](sol::variadic_args) {};
        auto ensureKey = [&](const char* key) {
            sol::object existing = scriptTable[key];
            if (!existing.valid() || existing.get_type() == sol::type::lua_nil)
                scriptTable[key] = noop;
        };
        ensureKey("configure");
        ensureKey("set_fade");
        ensureKey("show");
        ensureKey("hide");
        ensureKey("set_visible");
        ensureKey("update");
        ensureKey("destroy");
        ensureKey("set_text");

        setScriptTable(lua, resultPanel.get(), scriptTable);
        // Only a .gui that actually carried a <script> reports has_script() — HUDManager:setup/load_hud
        // gate on this before running the script's setup()/get_bounding_box_list().
        resultPanel->setHasScript(!scriptCode.empty());
        return resultPanel;
    }

    static sol::table guiScript(BaseWidget &w, sol::this_state ts) {
        sol::state_view l(ts);
        sol::object existing = getScriptTable(l, &w);
        if (existing.valid() && existing.get_type() == sol::type::table)
            return existing.as<sol::table>();
        sol::table t = l.create_table();
        auto noop = [](sol::variadic_args) {
        };
        t["configure"] = noop;
        t["set_fade"] = noop;
        t["show"] = noop;
        t["hide"] = noop;
        t["set_visible"] = noop;
        t["update"] = noop;
        t["destroy"] = noop;
        t["set_text"] = noop;
        // Persist so subsequent script() calls return the SAME table — HUD code stores per-widget
        // state here (e.g. text_panel:script().text_list); a fresh table each call would drop it.
        setScriptTable(l, &w, t);
        return t;
    }

    static sol::table guiChildren(BaseWidget &g, sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table t = lua.create_table();
        for (int i = 0; i < g.numChildren(); ++i)
            t[i + 1] = pushWidget(ts, g.sharedChildAt(i));
        return t;
    }

    static sol::table guiLineBreaks(BaseWidget &, sol::this_state ts) {
        sol::state_view l(ts);
        sol::table t = l.create_table();
        t[1] = 0;
        return t;
    }

    // The widget's actual colour, as a real Color. It used to hand back a hand-rolled table that
    // imitated Color's interface (with_alpha/unpack/red/…) and always reported white. That table
    // could not do ARITHMETIC, so `math.lerp(a, b, t) = a * (1 - t) + b * t` threw
    // "attempt to perform arithmetic on a table value" for every colour tween — e.g. the mission
    // briefing's flash animation, which lerps from `o:color()`. Returning the Color usertype fixes
    // both that and the wrong (always-white) value; it already provides r/g/b/a, red/green/blue/alpha,
    // with_* and unpack, plus the operators. Returned BY VALUE so Lua gets its own copy rather than a
    // reference into the widget.
    static core::Color guiColor(BaseWidget &g) { return g.color(); }

    static void gSetColor(BaseWidget &g, sol::object obj) {
        g.setColor(colorFromLua(obj));
    }

    static void gSetShape(BaseWidget &g, sol::variadic_args va) {
        if (va.size() >= 4) {
            g.setShape(va[0].get<float>(), va[1].get<float>(),
                       va[2].get<float>(), va[3].get<float>());
        } else if (va.size() == 1 && va[0].get_type() == sol::type::table) {
            sol::table t = va[0];
            g.setShape(t.get_or("x", g.x()), t.get_or("y", g.y()),
                       t.get_or("w", g.width()), t.get_or("h", g.height()));
        }
    }

    void registerGui(sol::state_view &lua) {
        // Cache the main Lua thread for animation coroutine binding (see s_guiMainLua).
        s_guiMainLua = lua.lua_state();

        // ---- BaseWidget ----
        lua.new_usertype<BaseWidget>(
            "BaseWidget",
            sol::no_constructor,
            // factories (any widget can create children)
            "gui", [](BaseWidget &g, sol::this_state ts, sol::variadic_args va) -> std::shared_ptr<PanelWidget> {
                if (va.size() > 0 && va[0].get_type() == sol::type::userdata) {
                    sol::object first = va[0];
                    if (first.is<core::Idstring>()) {
                        sol::state_view lua(ts);
                        auto result = loadGuiFile(first.as<core::Idstring>(), g, lua);
                        if (result) return result;
                    }
                }
                auto child = std::make_shared<PanelWidget>();
                g.addChild(child);
                return child;
            },
            "panel", [](BaseWidget &g, sol::object params) -> std::shared_ptr<PanelWidget> {
                auto child = std::make_shared<PanelWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table)
                    applyBaseParams(child.get(), params.as<sol::table>());
                return child;
            },
            "text", [](BaseWidget &g, sol::this_state ts, sol::object params) -> sol::object {
                sol::state_view lua(ts);
                if (!params.valid() || params.get_type() != sol::type::table) {
                    if (auto *tw = dynamic_cast<TextWidget *>(&g))
                        return sol::make_object(lua, tw->textValue());
                    return sol::make_object(lua, "");
                }
                auto child = std::make_shared<TextWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                applyBaseParams(child.get(), params.as<sol::table>());
                applyTextParams(child.get(), params.as<sol::table>());
                return sol::make_object(lua, child);
            },
            "fine_text", [](BaseWidget &g, sol::this_state ts, sol::object params) -> sol::object {
                sol::state_view lua(ts);
                if (!params.valid() || params.get_type() != sol::type::table)
                    return sol::nil;
                auto child = std::make_shared<TextWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                applyBaseParams(child.get(), params.as<sol::table>());
                applyTextParams(child.get(), params.as<sol::table>());
                return sol::make_object(lua, child);
            },
            "bitmap", [](BaseWidget &g, sol::object params) -> std::shared_ptr<BitmapWidget> {
                auto child = std::make_shared<BitmapWidget>();
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    applyBaseParams(child.get(), params.as<sol::table>());
                    applyBitmapParams(child.get(), params.as<sol::table>());
                }
                return child;
            },
            "rect", [](BaseWidget &g, sol::object params) -> std::shared_ptr<RectWidget> {
                auto child = std::make_shared<RectWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    applyBaseParams(child.get(), params.as<sol::table>());
                    applyRectParams(child.get(), params.as<sol::table>());
                }
                return child;
            },
            "gradient", [](BaseWidget &g, sol::object params) -> std::shared_ptr<RectWidget> {
                auto child = std::make_shared<RectWidget>();
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    applyBaseParams(child.get(), params.as<sol::table>());
                    applyRectParams(child.get(), params.as<sol::table>());
                }
                return child;
            },
            "multi_bitmap", [](BaseWidget &g, sol::object params) -> std::shared_ptr<MultiBitmapWidget> {
                auto child = std::make_shared<MultiBitmapWidget>();
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    sol::table t = params.as<sol::table>();
                    applyBaseParams(child.get(), t);
                    applyBitmapParams(child.get(), t);
                    // Diesel takes the frame list as `texture` (a table) or `textures`.
                    std::vector<std::string> images;
                    for (const char *key : {"textures", "texture"}) {
                        sol::object o = t[key];
                        if (o.valid() && o.get_type() == sol::type::table) {
                            sol::table tbl = o.as<sol::table>();
                            for (size_t i = 1; i <= tbl.size(); ++i)
                                if (tbl[i].valid()) images.push_back(tbl[i].get<std::string>());
                            break;
                        }
                    }
                    if (!images.empty()) child->setImages(std::move(images));
                    if (t["loop"].valid() && t["loop"].get<bool>()) child->play();
                }
                return child;
            },
            "polygon", [](BaseWidget &g, sol::object params) -> std::shared_ptr<PolygonWidget> {
                auto child = std::make_shared<PolygonWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    sol::table t = params.as<sol::table>();
                    applyBaseParams(child.get(), t);
                    sol::object pts = t["points"];
                    if (pts.valid() && pts.get_type() == sol::type::table) {
                        sol::table ptsTbl = pts.as<sol::table>();
                        for (size_t i = 1; i <= ptsTbl.size(); ++i) {
                            sol::object entry = ptsTbl[i];
                            if (entry.get_type() == sol::type::table) {
                                sol::table p = entry.as<sol::table>();
                                child->addPoint(p[1].valid() ? p[1].get<float>() : 0.f,
                                                p[2].valid() ? p[2].get<float>() : 0.f);
                            }
                        }
                    }
                }
                return child;
            },
            "polyline", [](BaseWidget &g, sol::object params) -> std::shared_ptr<PolylineWidget> {
                auto child = std::make_shared<PolylineWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    sol::table t = params.as<sol::table>();
                    applyBaseParams(child.get(), t);
                    sol::object pts = t["points"];
                    if (pts.valid() && pts.get_type() == sol::type::table) {
                        std::vector<std::pair<float, float>> points;
                        sol::table ptsTbl = pts.as<sol::table>();
                        for (size_t i = 1; i <= ptsTbl.size(); ++i) {
                            sol::object entry = ptsTbl[i];
                            if (entry.get_type() == sol::type::table) {
                                sol::table p = entry.as<sol::table>();
                                points.emplace_back(
                                    p[1].valid() ? p[1].get<float>() : 0.f,
                                    p[2].valid() ? p[2].get<float>() : 0.f);
                            }
                        }
                        child->setPoints(points);
                    }
                    child->setLineWidth(t.get_or("line_width", 1.f));
                    child->setClosed(t.get_or("closed", false));
                }
                return child;
            },
            "video", [](BaseWidget &g, sol::object params) -> std::shared_ptr<VideoWidget> {
                auto child = std::make_shared<VideoWidget>();
                child->setShape(0, 0, g.width(), g.height());
                g.addChild(child);
                if (params.valid() && params.get_type() == sol::type::table) {
                    sol::table t = params.as<sol::table>();
                    applyBaseParams(child.get(), t);
                    applyBitmapParams(child.get(), t);
                    // Load the clip and start playing (Diesel auto-plays unless the
                    // caller asks for a paused start, e.g. newunlockdialog's
                    // video_start_paused). setVideo overrides the bitmap texture with
                    // the decoded-frame texture, so it must run after applyBitmapParams.
                    sol::object vidObj = t["video"];
                    if (vidObj.valid() && vidObj.get_type() == sol::type::string) {
                        child->setVideo(vidObj.as<std::string>());
                        bool startPaused = t.get_or("video_start_paused", false);
                        if (!startPaused) child->play();
                    }
                }
                return child;
            },
            // child access (polymorphic)
            "child", [](BaseWidget &g, sol::this_state ts, sol::object arg) -> sol::object {
                if (arg.valid()) {
                    if (arg.get_type() == sol::type::string)
                        return pushWidget(ts, g.sharedChild(arg.as<std::string>()));
                    if (arg.get_type() == sol::type::number) {
                        int idx = arg.as<int>();
                        if (idx >= 0 && idx < g.numChildren())
                            return pushWidget(ts, g.sharedChildAt(idx));
                    }
                }
                return sol::nil;
            },
            "parent", [](BaseWidget &g, sol::this_state ts) -> sol::object {
                return pushWidget(ts, g.parent());
            },
            // NOTE: `children` is deliberately NOT here — see the PanelWidget usertype.
            "num_children", &BaseWidget::numChildren,
            "remove", [](BaseWidget &g, sol::this_state ts, sol::object child) {
                if (child.is<BaseWidget *>()) g.removeChild(child.as<BaseWidget *>());
            },
            "clear", [](BaseWidget &g) { g.clearChildren(); },
            // position & size
            "x", &BaseWidget::x,
            "y", &BaseWidget::y,
            "w", &BaseWidget::width,
            "h", [](BaseWidget &g) { return g.height(); },
            "width", &BaseWidget::width,
            "height", [](BaseWidget &g) { return g.height(); },
            "size", &BaseWidget::size,
            "position", &BaseWidget::position,
            "set_x", &BaseWidget::setX,
            "set_y", &BaseWidget::setY,
            "set_w", [](BaseWidget &g, float v) { g.setW(v); },
            "set_h", [](BaseWidget &g, float v) { g.setH(v); },
            // set_width/set_height are Diesel aliases of set_w/set_h — they relayout children
            // (grow children resize, centered/right children reposition). Routing them to the
            // raw m_rect setter skipped that relayout: e.g. specializationguinew shrinks a
            // title_panel via set_width to its measured text width, but the halign="grow"
            // title_text kept its old (wider) box and stayed centered, so the panel's clip
            // scissored off the right half of the perk-deck name. Use setW/setH like set_w/h.
            "set_width", [](BaseWidget &g, float v) { g.setW(v); },
            "set_height", [](BaseWidget &g, float v) { g.setH(v); },
            "set_shape", &gSetShape,
            "shape", &BaseWidget::shape,
            "set_size", [](BaseWidget &g, float w, float h) {
                g.setW(w);
                g.setH(h);
            },
            "set_position", [](BaseWidget &g, float x, float y) {
                g.setX(x);
                g.setY(y);
            },
            "move", [](BaseWidget &g, float dx, float dy) {
                g.setX(g.x() + dx);
                g.setY(g.y() + dy);
            },
            // visibility & appearance
            "set_visible", &BaseWidget::setVisible,
            "visible", &BaseWidget::visible,
            "tree_visible", [](BaseWidget &g) -> bool {
                for (BaseWidget* w = &g; w; w = w->parent())
                    if (!w->visible()) return false;
                return true;
            },
            "set_alpha", &BaseWidget::setAlpha,
            "alpha", &BaseWidget::alpha,
            "hide", &BaseWidget::hide,
            "show", &BaseWidget::show,
            "set_color", &gSetColor,
            "color", &guiColor,
            "set_layer", [](BaseWidget &g, int v) { g.setLayer(v); },
            "layer", &BaseWidget::layer,
            "name", &BaseWidget::name,
            // Stable unique handle, used by scripts as a table key (e.g. timergui._original_colors[child:key()]).
            "key", [](BaseWidget &g) { return reinterpret_cast<void *>(&g); },
            "alive", &BaseWidget::alive,
            // center & edges
            "center_x", &BaseWidget::centerX,
            "center_y", &BaseWidget::centerY,
            "center", &BaseWidget::center,
            "right", &BaseWidget::right,
            "bottom", &BaseWidget::bottom,
            "top", &BaseWidget::top,
            "left", &BaseWidget::left,
            "set_center", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width() * 0.5f);
                g.setY(y - g.height() * 0.5f);
            },
            "set_center_x", [](BaseWidget &g, float v) { g.setX(v - g.width() * 0.5f); },
            "set_center_y", [](BaseWidget &g, float v) { g.setY(v - g.height() * 0.5f); },
            "set_right", [](BaseWidget &g, float v) { g.setX(v - g.width()); },
            "set_bottom", [](BaseWidget &g, float v) { g.setY(v - g.height()); },
            "set_top", [](BaseWidget &g, float v) { g.setY(v); },
            "set_left", [](BaseWidget &g, float v) { g.setX(v); },
            // corner setters
            "set_lefttop", [](BaseWidget &g, float x, float y) {
                g.setX(x);
                g.setY(y);
            },
            "set_topleft", [](BaseWidget &g, float x, float y) {
                g.setX(x);
                g.setY(y);
            },
            "set_leftbottom", [](BaseWidget &g, float x, float y) {
                g.setX(x);
                g.setY(y - g.height());
            },
            "set_bottomleft", [](BaseWidget &g, float x, float y) {
                g.setX(x);
                g.setY(y - g.height());
            },
            "set_righttop", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width());
                g.setY(y);
            },
            "set_topright", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width());
                g.setY(y);
            },
            "set_rightbottom", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width());
                g.setY(y - g.height());
            },
            "set_bottomright", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width());
                g.setY(y - g.height());
            },
            // corner getters
            "rightbottom", [](BaseWidget &g) { return std::make_tuple(g.right(), g.bottom()); },
            "lefttop", [](BaseWidget &g) { return std::make_tuple(g.left(), g.top()); },
            "leftbottom", [](BaseWidget &g) { return std::make_tuple(g.left(), g.bottom()); },
            "righttop", [](BaseWidget &g) { return std::make_tuple(g.right(), g.top()); },
            // world position
            "world_x", [](BaseWidget &g) { return g.worldX(); },
            "world_y", [](BaseWidget &g) { return g.worldY(); },
            "world_top", [](BaseWidget &g) { return g.worldY(); },
            "world_bottom", [](BaseWidget &g) { return g.worldY() + g.height(); },
            "world_left", [](BaseWidget &g) { return g.worldX(); },
            "world_right", [](BaseWidget &g) { return g.worldX() + g.width(); },
            "world_center_x", [](BaseWidget &g) { return g.worldX() + g.width() * 0.5f; },
            "world_center_y", [](BaseWidget &g) { return g.worldY() + g.height() * 0.5f; },
            "world_center", [](BaseWidget &g) {
                return std::make_tuple(g.worldX() + g.width() * 0.5f, g.worldY() + g.height() * 0.5f);
            },
            "world_position", [](BaseWidget &g) { return std::make_tuple(g.worldX(), g.worldY()); },
            "world_lefttop", [](BaseWidget &g) { return std::make_tuple(g.worldX(), g.worldY()); },
            "world_rightbottom", [](BaseWidget &g) {
                return std::make_tuple(g.worldX() + g.width(), g.worldY() + g.height());
            },
            "world_leftbottom", [](BaseWidget &g) {
                return std::make_tuple(g.worldX(), g.worldY() + g.height());
            },
            "world_righttop", [](BaseWidget &g) {
                return std::make_tuple(g.worldX() + g.width(), g.worldY());
            },
            "world_layer", &BaseWidget::worldLayer,
            "set_world_layer", [](BaseWidget &g, int v) {
                int parentLayer = g.parent() ? g.parent()->worldLayer() : 0;
                g.setLayer(v - parentLayer);
            },
            // world setters
            "set_world_x", [](BaseWidget &g, float v) { g.setX(v - g.worldX() + g.x()); },
            "set_world_y", [](BaseWidget &g, float v) { g.setY(v - g.worldY() + g.y()); },
            "set_world_lefttop", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.worldX() + g.x());
                g.setY(y - g.worldY() + g.y());
            },
            "set_world_rightbottom", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width() - g.worldX() + g.x());
                g.setY(y - g.height() - g.worldY() + g.y());
            },
            "set_world_leftbottom", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.worldX() + g.x());
                g.setY(y - g.height() - g.worldY() + g.y());
            },
            "set_world_righttop", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width() - g.worldX() + g.x());
                g.setY(y - g.worldY() + g.y());
            },
            "set_world_top", [](BaseWidget &g, float v) { g.setY(v - g.worldY() + g.y()); },
            "set_world_bottom", [](BaseWidget &g, float v) { g.setY(v - g.height() - g.worldY() + g.y()); },
            "set_world_left", [](BaseWidget &g, float v) { g.setX(v - g.worldX() + g.x()); },
            "set_world_right", [](BaseWidget &g, float v) { g.setX(v - g.width() - g.worldX() + g.x()); },
            "set_world_center_x", [](BaseWidget &g, float v) { g.setX(v - g.width() * 0.5f - g.worldX() + g.x()); },
            "set_world_center_y", [](BaseWidget &g, float v) { g.setY(v - g.height() * 0.5f - g.worldY() + g.y()); },
            "set_world_center", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.width() * 0.5f - g.worldX() + g.x());
                g.setY(y - g.height() * 0.5f - g.worldY() + g.y());
            },
            "set_world_position", [](BaseWidget &g, float x, float y) {
                g.setX(x - g.worldX() + g.x());
                g.setY(y - g.worldY() + g.y());
            },
            "set_world_shape", [](BaseWidget &g, float x, float y, float w, float h, sol::variadic_args) {
                g.setX(x - g.worldX() + g.x());
                g.setY(y - g.worldY() + g.y());
                g.setW(w);
                g.setH(h);
            },
            // misc
            "rotation", &BaseWidget::rotation,
            "set_rotation", [](BaseWidget &g, float deg) {
                g.setRotation(core::math::Quaternion({0, 0, 1}, deg * 3.14159265f / 180.f));
                g.setRotationDeg(deg);
            },
            "set_clip", &BaseWidget::setClip,
            "has_script", &BaseWidget::hasScript,
            "inside", &BaseWidget::inside,
            "outside", [](BaseWidget &g, float x, float y) { return !g.inside(x, y); },
            "script", &guiScript,
            "animate", &gAnimate,
            "stop", [](BaseWidget &g, sol::variadic_args) {
                g.stopAnimations();
            },
            "set_debug", [](BaseWidget &, sol::variadic_args) {
            },
            "set_blend_mode", [](BaseWidget &, sol::variadic_args) {
            },
            "destroy", [](BaseWidget &, sol::variadic_args) {
            },
            "rotate", [](BaseWidget &g, float deg) {
                // Relative rotation by deg degrees around Z. The loading spinner spins by
                // calling indicator:rotate(180 * dt) every frame. Wrap to keep precision
                // bounded over long-running animations.
                float newDeg = std::fmod(g.rotationDeg() + deg, 360.f);
                g.setRotation(core::math::Quaternion({0, 0, 1}, newDeg * 3.14159265f / 180.f));
                g.setRotationDeg(newDeg);
            },
            "grow", &BaseWidget::setGrow,
            "set_render_template", [](BaseWidget &g, const std::string &t) { g.setRenderTemplate(t); },
            // Getter form: menuitemmultichoice's scrolling clone copies the source text's
            // render_template into the clone's text{} params. Returns "" when unset (harmless).
            "render_template", [](const BaseWidget &g) -> const std::string & { return g.renderTemplate(); },
            // alignment (common — layout alignment for parent resize)
            "set_align", [](BaseWidget &g, const std::string &h, sol::optional<std::string> v) {
                if (h == "center") g.setHAlign(ui::HAlign::Center);
                else if (h == "right") g.setHAlign(ui::HAlign::Right);
                else g.setHAlign(ui::HAlign::Left);
                if (v.has_value()) {
                    if (*v == "center") g.setVAlign(ui::VAlign::Center);
                    else if (*v == "bottom") g.setVAlign(ui::VAlign::Bottom);
                    else g.setVAlign(ui::VAlign::Top);
                }
            },
            // Diesel align modes: "grow" forces the child to the parent's full extent;
            // "scale" scales the child's position+size proportionally on a parent resize
            // (BoxGuiObject borders use valign/halign "scale" on 2x10 corner ticks — grow
            // would stretch them into full-length sides). They are mutually exclusive.
            "set_halign", [](BaseWidget &g, const std::string &a) {
                g.setHAlign(ui::HAlign::Left); g.setLayoutGrowH(false); g.setScaleH(false);
                if (a == "center") g.setHAlign(ui::HAlign::Center);
                else if (a == "right") g.setHAlign(ui::HAlign::Right);
                else if (a == "grow") g.setLayoutGrowH(true);
                else if (a == "scale") g.setScaleH(true);
            },
            "set_vertical", [](BaseWidget &g, const std::string &v) {
                g.setVAlign(ui::VAlign::Top); g.setLayoutGrowV(false); g.setScaleV(false);
                if (v == "center") g.setVAlign(ui::VAlign::Center);
                else if (v == "bottom") g.setVAlign(ui::VAlign::Bottom);
                else if (v == "grow") g.setLayoutGrowV(true);
                else if (v == "scale") g.setScaleV(true);
            },
            "set_valign", [](BaseWidget &g, const std::string &v) {
                g.setVAlign(ui::VAlign::Top); g.setLayoutGrowV(false); g.setScaleV(false);
                if (v == "center") g.setVAlign(ui::VAlign::Center);
                else if (v == "bottom") g.setVAlign(ui::VAlign::Bottom);
                else if (v == "grow") g.setLayoutGrowV(true);
                else if (v == "scale") g.setScaleV(true);
            },
            // noop safe-defaults for type-specific methods
            "set_text", [](BaseWidget &, sol::variadic_args) {
            },
            "set_font", [](BaseWidget &, sol::variadic_args) {
            },
            "set_font_size", [](BaseWidget &, sol::variadic_args) {
            },
            "set_wrap", [](BaseWidget &, sol::variadic_args) {
            },
            "set_word_wrap", [](BaseWidget &, sol::variadic_args) {
            },
            "set_texture", [](BaseWidget &, sol::variadic_args) {
            },
            "set_image", [](BaseWidget &, sol::variadic_args) {
            },
            "set_texture_rect", [](BaseWidget &, sol::variadic_args) {
            },
            "set_gradient_points", [](BaseWidget &, sol::variadic_args) {
            },
            "text_rect", [](BaseWidget &g) { return std::make_tuple(g.worldX(), g.worldY(), g.width(), g.height()); },
            "texture_width", [](BaseWidget &g) { return g.width(); },
            "texture_height", [](BaseWidget &g) { return g.height(); },
            "font_size", [](BaseWidget &) { return 0; },
            "font_scale", [](BaseWidget &) { return 1.0f; },
            "wrap", [](BaseWidget &) { return false; },
            "word_wrap", [](BaseWidget &) { return false; },
            "line_breaks", &guiLineBreaks,
            "line_height", [](BaseWidget &) { return 16.f; },
            "selection", [](BaseWidget &) { return std::make_tuple(0, 0); },
            "selection_rect", [](BaseWidget &g) { return std::make_tuple(g.worldX(), g.worldY(), 0.f, g.height()); },
            "button_press", [](BaseWidget &, sol::object) {
            },
            "button_click", [](BaseWidget &, sol::object) {
            },
            "button_release", [](BaseWidget &, sol::object) {
            },
            "set_range_color", [](BaseWidget &, sol::variadic_args) {
            },
            "clear_range_color", [](BaseWidget &, sol::variadic_args) {
            },
            "set_texture_coordinates", [](BaseWidget &, sol::variadic_args) {
            },
            "mouse_move", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseMoveCallback(makeWidgetMoveFn(ts, std::move(cb)));
            },
            "mouse_press", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMousePressCallback(makeWidgetButtonFn(ts, std::move(cb)));
            },
            "mouse_release", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseReleaseCallback(makeWidgetButtonFn(ts, std::move(cb)));
            },
            "mouse_click", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseClickCallback(makeWidgetButtonFn(ts, std::move(cb)));
            },
            "mouse_double_click", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseDoubleClickCallback(makeWidgetButtonFn(ts, std::move(cb)));
            },
            "mouse_enter", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseEnterCallback(makeWidgetVoidFn(ts, std::move(cb)));
            },
            "mouse_leave", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseLeaveCallback(makeWidgetVoidFn(ts, std::move(cb)));
            },
            // Diesel calls the leave handler "mouse_exit"; same callback.
            "mouse_exit", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnMouseLeaveCallback(makeWidgetVoidFn(ts, std::move(cb)));
            },
            "set_name", [](BaseWidget &w, const std::string& n) { w.setName(n); },
            "root", [](BaseWidget &g, sol::this_state ts) -> sol::object {
                BaseWidget* r = &g;
                while (r->parent()) r = r->parent();
                return pushWidget(ts, r);
            },
            // No world-space transform in our gui; world_shape == shape.
            "world_shape", &BaseWidget::shape,
            "set_script", [](BaseWidget &w, sol::this_state ts, sol::table t) {
                setScriptTable(sol::state_view(ts), &w, t);
                w.setHasScript(true);
            },
            // after(t, fn): deferred callback scheduling (animation helper). No-op — we don't run the
            // gui coroutine scheduler; callers that rely on it degrade gracefully.
            "after", [](BaseWidget&, sol::variadic_args) {},
            "axis_move", [](BaseWidget &w, sol::protected_function cb, sol::this_state ts) {
                w.setOnAxisMoveCallback(makeWidgetMoveFn(ts, std::move(cb)));
            },
            "key_press", [](BaseWidget &w, sol::object cb, sol::this_state ts) {
                if (cb.get_type() == sol::type::function) {
                    w.setOnKeyPressCallback(makeWidgetKeyFn(ts, cb.as<sol::protected_function>()));
                } else {
                    w.setOnKeyPressCallback(nullptr);
                }
            },
            "key_release", [](BaseWidget &w, sol::object cb, sol::this_state ts) {
                if (cb.get_type() == sol::type::function) {
                    w.setOnKeyReleaseCallback(makeWidgetKeyFn(ts, cb.as<sol::protected_function>()));
                } else {
                    w.setOnKeyReleaseCallback(nullptr);
                }
            },
            "key_click", [](BaseWidget &w, sol::object cb, sol::this_state ts) {
                if (cb.get_type() == sol::type::function) {
                    w.setOnKeyClickCallback(makeWidgetKeyFn(ts, cb.as<sol::protected_function>()));
                } else {
                    w.setOnKeyClickCallback(nullptr);
                }
            },
            "enter_text", [](BaseWidget &w, sol::object cb, sol::this_state ts) {
                if (cb.get_type() == sol::type::function) {
                    w.setOnEnterTextCallback(makeWidgetTextFn(ts, cb.as<sol::protected_function>()));
                } else {
                    w.setOnEnterTextCallback(nullptr);
                }
            }
        );

        // ---- PanelWidget ----
        lua.new_usertype<PanelWidget>(
            "PanelWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BaseWidget>(),
            // `children` lives ONLY on Panel, exactly as in Diesel: the panel binding table
            // (clear/panel/rect/bitmap/multi_bitmap/text/gradient/polyline/
            // polygon/unit/video/gui/remove/num_children/child/children) carries it, and the
            // shared GuiObject table (colour/rotation/render_template/texture…)
            // does not. Script relies on that: `if object.children then` is THE idiom for
            // "is this child a panel, recurse into it" — used by every recursive colour /
            // alpha / rounding walk in the HUD and menus. With `children` on the base type
            // every leaf answered truthily, so those walks recursed into an empty list and
            // silently skipped the leaf. TimerGui:_set_jammed does the leaf work in the
            // `else`, which is why a jammed drill kept its normal palette while its texts
            // (set unconditionally after the loop) did switch to "drill jammed"/"error".
            "children", &guiChildren
        );

        // ---- TextWidget ----
        lua.new_usertype<TextWidget>(
            "TextWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BaseWidget>(),
            "set_align", [](TextWidget &g, const std::string &a) {
                if (a == "center") g.setTextAlign(ui::TextAlign::Center);
                else if (a == "right") g.setTextAlign(ui::TextAlign::Right);
                else if (a == "justified") g.setTextAlign(ui::TextAlign::Justified);
                else g.setTextAlign(ui::TextAlign::Left);
            },
            // Getter form: contractbrokergui's update_caret reads text:align() to place the
            // search caret ("center" -> caret at box middle, else at right edge).
            "align", [](const TextWidget &g) -> std::string {
                switch (g.textAlign()) {
                    case ui::TextAlign::Center: return "center";
                    case ui::TextAlign::Right: return "right";
                    case ui::TextAlign::Justified: return "justified";
                    default: return "left";
                }
            },
            "set_text", &TextWidget::setText,
            "set_font", [](TextWidget &g, const std::string &fontName) {
                auto *f = render::font::FontManager::instance()->getFont(fontName, g.fontSize());
                if (f) g.setFont(f);
            },
            "set_font_size", &TextWidget::setFontSize,
            "set_wrap", [](TextWidget &g, bool v) { g.setWrap(v); },
            "set_word_wrap", [](TextWidget &g, bool v) { g.setWordWrap(v); },
            "wrap", &TextWidget::wrap,
            "word_wrap", &TextWidget::wordWrap,
            "font_size", &TextWidget::fontSize,
            "font_scale", [](const TextWidget &g) -> float {
                auto *f = g.font();
                if (f && g.fontSize() > 0) {
                    float lineH = static_cast<float>(f->getLineHeight());
                    if (lineH > 0)
                        return static_cast<float>(g.fontSize()) / lineH;
                }
                return 1.0f;
            },
            "text_rect", [](TextWidget &g) {
                auto [x, y, w, h] = g.textRect();
                return std::make_tuple(x, y, w, h);
            },
            "line_height", [](const TextWidget &g) -> float {
                const float h = g.lineHeight();
                if (h > 0.f) return h;
                return g.fontSize() > 0 ? static_cast<float>(g.fontSize()) : 16.f;
            },
            "text", [](const TextWidget &g) -> std::string { return g.textValue(); },
            "font", [](const TextWidget &g) -> std::string {
                auto *f = g.font();
                return f ? f->getName() : "";
            },
            "set_font_scale", [](TextWidget &g, float s) {
                auto *f = g.font();
                if (f) {
                    float rawSize = (f->getBase() > 0) ? static_cast<float>(f->getBase())
                                                       : static_cast<float>(f->getLineHeight());
                    g.setFontSize(static_cast<int>(rawSize * s));
                }
            },
            "raw_font_size", [](const TextWidget &g) -> float {
                auto *f = g.font();
                if (!f) return 0.f;
                return (f->getBase() > 0) ? static_cast<float>(f->getBase())
                                          : static_cast<float>(f->getLineHeight());
            },
            "set_kern", &TextWidget::setKern,
            "kern", &TextWidget::kern,
            "set_monospace", &TextWidget::setMonospace,
            "monospace", &TextWidget::monospace,
            "set_vertical", [](TextWidget &g, const std::string &v) {
                g.setVertical(v == "top_bottom" || v == "top" || v == "true");
            },
            "vertical", [](const TextWidget &g) -> std::string {
                return g.vertical() ? "top_bottom" : "none";
            },
            "set_direction", &TextWidget::setDirection,
            "direction", &TextWidget::direction,
            "number_of_lines", &TextWidget::numberOfLines,
            "set_selection", [](TextWidget &g, int s, int e) { g.setSelection(s, e); },
            "selection", [](TextWidget &g) { return g.selection(); },
            "replace_text", [](TextWidget &g, const std::string &text) { g.replaceText(text); },
            "selected_text", [](TextWidget &g) { return g.selectedText(); },
            "set_selection_color", [](TextWidget &g, float r, float gr, float b, float a) {
                g.setSelectionColor({r, gr, b, a});
            },
            "selection_color", [](const TextWidget &g) {
                auto &c = g.selectionColor();
                return std::make_tuple(c.r, c.g, c.b, c.a);
            },
            "selection_rect", [](TextWidget &g) { return g.selectionRect(); },
            "point_to_index", [](TextWidget &g, float x, float y) { return g.pointToIndex(x, y); },
            "set_range_color", [](TextWidget &g, int start, int stop, sol::object color) {
                g.setRangeColor(start, stop, colorFromLua(color));
            },
            "clear_range_color", [](TextWidget &g, sol::variadic_args) { g.clearRangeColor(); },
            "character_rect", [](TextWidget &g, int index) {
                // Lua indexes characters from 1; the layout stores 0-based codepoint indices.
                return g.characterRect(index - 1);
            },
            "line_breaks", [](TextWidget &g, sol::this_state ts) {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (const int cp : g.lineBreaks()) t[i++] = cp;
                return t;
            }
        );

        // ---- BitmapWidget ----
        lua.new_usertype<BitmapWidget>(
            "BitmapWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BaseWidget>(),
            "set_texture", [](BitmapWidget &g, sol::object t) {
                g.setTexture(textureArg(t));
                resolveBitmapSize(&g);
            },
            "set_image", [](BitmapWidget &g, sol::object t, sol::variadic_args va) {
                g.setTexture(textureArg(t));
                resolveBitmapSize(&g);
                if (va.size() >= 4) {
                    auto *L = va.lua_state();
                    auto safeFloat = [L](int idx) -> float {
                        return lua_isnumber(L, idx) ? static_cast<float>(lua_tonumber(L, idx)) : 0.f;
                    };
                    g.setTextureRect({
                        safeFloat(va.stack_index() + 0),
                        safeFloat(va.stack_index() + 1),
                        safeFloat(va.stack_index() + 2),
                        safeFloat(va.stack_index() + 3)
                    });
                }
            },
            "set_texture_rect", [](BitmapWidget &g, float x, float y, float w, float h) {
                g.setTextureRect({x, y, w, h});
            },
            "texture_width", &BitmapWidget::textureWidth,
            "texture_height", &BitmapWidget::textureHeight,
            "texture_name", [](const BitmapWidget &g) { return g.textureName(); },
            "set_material_configuration", [](BitmapWidget &g, const std::string &m) {
                g.setMaterialConfiguration(m);
            },
            "material_configuration", [](const BitmapWidget &g) { return g.materialConfiguration(); },
            "set_channels", [](sol::this_state, BitmapWidget &g, sol::variadic_args va) {
                std::vector<std::string> ch;
                for (auto a : va) {
                    if (a.get_type() == sol::type::table) {
                        sol::table t = a.as<sol::table>();
                        for (size_t i = 1; i <= t.size(); ++i)
                            if (t[i].valid()) ch.push_back(t[i].get<std::string>());
                    } else if (a.get_type() == sol::type::string) {
                        ch.push_back(a.get<std::string>());
                    }
                }
                g.setChannels(std::move(ch));
            },
            "channels", [](sol::this_state ts, const BitmapWidget &g) {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (const auto &c : g.channels()) t[i++] = c;
                return t;
            },
            "set_blend_mode", [](BitmapWidget &g, const std::string &m) {
                g.setBlendMode(blendModeFrom(m));
            },
            "set_texture_coordinates", [](BitmapWidget &g, sol::object tl, sol::object tr,
                                          sol::object bl, sol::object br) {
                auto getXY = [](const sol::object &o) -> std::pair<float, float> {
                    if (o.is<core::math::Vector3>()) {
                        auto v = o.as<core::math::Vector3>();
                        return {v.x, v.y};
                    }
                    return {0.f, 0.f};
                };
                auto [tlX, tlY] = getXY(tl);
                auto [trX, trY] = getXY(tr);
                auto [blX, blY] = getXY(bl);
                auto [brX, brY] = getXY(br);
                g.setTextureCoordinates(tlX, tlY, trX, trY, blX, blY, brX, brY);
            }
        );

        // ---- RectWidget ----
        lua.new_usertype<RectWidget>(
            "RectWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BaseWidget>(),
            "add_gradient_point", [](RectWidget &g, float pos, sol::object color) {
                auto pts = g.gradientPoints();
                pts.emplace_back(pos, colorFromLua(color));
                g.setGradientPoints(pts);
            },
            "set_gradient_points", [](RectWidget &g, sol::this_state ts, sol::object pts) {
                if (pts.valid() && pts.get_type() == sol::type::table) {
                    std::vector<std::pair<float, core::Color> > result;
                    pts.push();
                    for (int i = 1;; i += 2) {
                        lua_pushinteger(ts, i);
                        lua_gettable(ts, -2);
                        float pos = lua_isnumber(ts, -1) ? static_cast<float>(lua_tonumber(ts, -1)) : -1.0f;
                        lua_pop(ts, 1);
                        if (pos < 0.0f) break;

                        lua_pushinteger(ts, i + 1);
                        lua_gettable(ts, -2);
                        core::Color c = colorFromLua(sol::stack_object(ts, -1));
                        lua_pop(ts, 1);

                        result.emplace_back(pos, c);
                    }
                    lua_pop(ts, 1);
                    g.setGradientPoints(result);
                }
            }
        );

        // ---- PolylineWidget ----
        // ---- MultiBitmapWidget ----
        lua.new_usertype<MultiBitmapWidget>(
            "MultiBitmapWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BitmapWidget, BaseWidget>(),
            "set_images", [](MultiBitmapWidget &g, sol::table t) {
                std::vector<std::string> images;
                for (size_t i = 1; i <= t.size(); ++i)
                    if (t[i].valid()) images.push_back(t[i].get<std::string>());
                g.setImages(std::move(images));
            },
            "frames", &MultiBitmapWidget::frames,
            "frame_num", &MultiBitmapWidget::frames,
            "current_frame", &MultiBitmapWidget::currentFrame,
            "goto_frame", &MultiBitmapWidget::gotoFrame,
            "goto_time", &MultiBitmapWidget::gotoTime,
            "play", [](MultiBitmapWidget &g, sol::variadic_args) { g.play(); },
            "pause", [](MultiBitmapWidget &g, sol::variadic_args) { g.pause(); },
            "rewind", [](MultiBitmapWidget &g, sol::variadic_args) { g.rewind(); },
            "set_loop_count", &MultiBitmapWidget::setLoopCount,
            "loop_count", &MultiBitmapWidget::loopCount
        );

        // ---- PolygonWidget ----
        lua.new_usertype<PolygonWidget>(
            "PolygonWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BaseWidget>(),
            "set_points", [](PolygonWidget &g, sol::table pts) {
                std::vector<std::pair<float, float>> points;
                for (size_t i = 1; i <= pts.size(); ++i) {
                    sol::object entry = pts[i];
                    if (entry.get_type() == sol::type::table) {
                        sol::table p = entry.as<sol::table>();
                        points.emplace_back(p[1].valid() ? p[1].get<float>() : 0.f,
                                            p[2].valid() ? p[2].get<float>() : 0.f);
                    }
                }
                g.setPoints(points);
            },
            "add_point", [](PolygonWidget &g, sol::object a, sol::variadic_args va) {
                if (a.is<core::math::Vector3>()) {
                    const auto v = a.as<core::math::Vector3>();
                    g.addPoint(v.x, v.y);
                } else {
                    g.addPoint(a.as<float>(), va.size() > 0 ? va[0].get<float>() : 0.f);
                }
            },
            "clear_points", [](PolygonWidget &g, sol::variadic_args) { g.clearPoints(); },
            "points", [](sol::this_state ts, const PolygonWidget &g) {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                int i = 1;
                for (const auto &[x, y] : g.points()) {
                    sol::table p = l.create_table();
                    p[1] = x;
                    p[2] = y;
                    t[i++] = p;
                }
                return t;
            }
        );

        lua.new_usertype<PolylineWidget>(
            "PolylineWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BaseWidget>(),
            "set_points", [](PolylineWidget &g, sol::table pts) {
                std::vector<std::pair<float, float>> points;
                for (size_t i = 1; i <= pts.size(); ++i) {
                    sol::object entry = pts[i];
                    if (entry.get_type() == sol::type::table) {
                        sol::table p = entry.as<sol::table>();
                        points.emplace_back(
                                    p[1].valid() ? p[1].get<float>() : 0.f,
                                    p[2].valid() ? p[2].get<float>() : 0.f);
                    }
                }
                g.setPoints(points);
            },
            "set_line_width", &PolylineWidget::setLineWidth,
            "line_width", &PolylineWidget::lineWidth,
            "set_closed", &PolylineWidget::setClosed,
            "closed", &PolylineWidget::closed
        );

        // ---- VideoWidget ----
        lua.new_usertype<VideoWidget>(
            "VideoWidget",
            sol::no_constructor,
            sol::base_classes, sol::bases<BitmapWidget, BaseWidget>(),
            "play", &VideoWidget::play,
            "pause", &VideoWidget::pause,
            "rewind", &VideoWidget::rewind,
            "goto_frame", &VideoWidget::gotoFrame,
            "goto_time", &VideoWidget::gotoTime,
            "set_video", &VideoWidget::setVideo,
            "video_width", &VideoWidget::videoWidth,
            "video_height", &VideoWidget::videoHeight,
            "length", &VideoWidget::length,
            "frames", &VideoWidget::frames,
            "frame_num", &VideoWidget::frameNum,
            "current_frame", &VideoWidget::currentFrame,
            "loop_count", &VideoWidget::loopCount,
            "set_volume_gain", &VideoWidget::setVolumeGain,
            "set_use_bink_wait", &VideoWidget::setUseBinkWait
        );

        // ---- Workspace ----
        lua.new_usertype<Workspace>(
            "Workspace",
            sol::no_constructor,
            "panel", static_cast<PanelWidget *(Workspace::*)()>(&Workspace::panel),
            "set_visible", &Workspace::setVisible,
            "show", &Workspace::show,
            "hide", &Workspace::hide,
            "visible", &Workspace::visible,
            "set_timer", [](Workspace &, sol::object) {
            },
            // Object/linked workspaces: distance fade-out + freeze (editable_gui:lock_gui). No-op for now.
            "set_cull_distance", [](Workspace &, sol::variadic_args) {},
            "set_frozen", [](Workspace &, sol::variadic_args) {},
            // MousePointerManager:_setup does ws:set_absolute_mouse(1,1,0,0) to enable absolute
            // mouse mode. No-op for now (a cursor already renders); refine if pointer input needs it.
            "set_absolute_mouse", [](Workspace &, sol::variadic_args) {},
            "key", &Workspace::key,
            "screen_x", &Workspace::screenX,
            "screen_y", &Workspace::screenY,
            "screen_width", &Workspace::screenWidth,
            "gui", &Workspace::gui,
            "set_linked", [](Workspace &, sol::variadic_args) {
            },
            "set_screen", &Workspace::setScreen,
            "alive", &Workspace::alive,
            "width", &Workspace::width,
            "height", &Workspace::height,
            "w", &Workspace::w,
            "h", &Workspace::h,
            "h", &Workspace::h,
            // world_to_screen(camera, world_point) -> Vector3 : the world point projected
            // into the workspace's 2D space (x, y in workspace pixels, z unused). Callers
            // index the result as .x/.y (no nil-check), so this always returns a Vector3.
            // Uses the same view-proj the scene is rendered with (see Scene::renderWithCamera),
            // so a tag lands exactly where the 3D point draws. The engine's screen y grows down.
            "world_to_screen", [](sol::this_state ts, Workspace& ws, sol::object camObj,
                                  sol::variadic_args args) -> core::math::Vector3 {
                render::Camera* cam = camObj.is<render::Camera*>() ? camObj.as<render::Camera*>() : nullptr;
                if (!cam) return {0.f, 0.f, 0.f};

                const auto camPos = cam->position();
                const auto camRot = cam->rotation();
                const auto right = camRot.xAxis();
                const auto fwd   = camRot.yAxis();
                const auto up    = camRot.zAxis();

                const float fovRad = cam->fov() * 3.14159265358979f / 180.f;
                const float t   = std::tan(fovRad * 0.5f);
                render::CameraProjection proj;
                proj.position = camPos;
                proj.right    = right;
                proj.forward  = fwd;
                proj.up       = up;
                proj.projX    = 1.f / (cam->widthMultiplier() * t);
                proj.projY    = cam->aspectRatio() / t;

                // The result is in THIS workspace's local space, and a workspace is not
                // necessarily the whole screen: Gui::draw paints a widget at local (lx,ly) onto
                // screen pixel (screenX + lx*scale, screenY + ly*scale), and gui_data lays the
                // saferect out with set_screen(w, h, safe_rect.x, safe_rect.y, safe_rect.width).
                // So project to full-screen pixels first, then undo that placement. Treating the
                // workspace as fullscreen (mapping NDC straight onto 0..width) only happens to
                // agree while the safe rect covers the screen, and skews waypoints otherwise.
                // The screen size comes from Lua's RenderSettings because that is the very value
                // gui_data used to compute the workspace rect — reading it keeps the two in step.
                float RW = 1920.f, RH = 1080.f;
                if (sol::optional<sol::table> rs = sol::state_view(ts)["RenderSettings"]) {
                    if (sol::optional<sol::table> res = (*rs)["resolution"]) {
                        RW = (*res)["x"].get_or(RW);
                        RH = (*res)["y"].get_or(RH);
                    }
                }
                const float sc = ws.scale() > 1e-6f ? ws.scale() : 1.f;

                core::math::Vector3 p{0.f, 0.f, 0.f};
                for (auto a : args) {
                    if (a.is<core::math::Vector3>()) p = a.as<core::math::Vector3>();
                    else if (a.is<SceneNode*>()) { if (auto* o = a.as<SceneNode*>()) p = o->getPosition(); }
                }

                // The projection itself does NOT clip against the near plane, and it divides by
                // the ABSOLUTE depth — see render/ScreenProjection.hpp. A point behind the camera
                // keeps the side of the screen it is really on and slides far past the edge, which
                // is what makes the off-screen objective arrow swing around as the player turns
                // away. Clipping here (returning a fixed 0,0) froze that arrow in one spot, since
                // HUDManager:_update_waypoints derives its direction from this result minus the
                // panel centre. Scripts decide visibility themselves, via dot(cam_fwd, dir).
                const auto ndc = render::projectToNdc(proj, p);
                const float sx = (ndc.x * 0.5f + 0.5f) * RW;
                const float sy = (0.5f - ndc.y * 0.5f) * RH;
                return {(sx - ws.screenX()) / sc, (sy - ws.screenY()) / sc, 0.f};
            },
            "connect_mouse", &Workspace::connectMouse,
            "feed_mouse_position", &Workspace::feedMousePosition,
            "feed_mouse_pressed", [](Workspace& ws, const core::Idstring& id) {
                ws.feedMousePressed(id.raw_hash());
            },
            "feed_mouse_released", [](Workspace& ws, const core::Idstring& id) {
                ws.feedMouseReleased(id.raw_hash());
            },
            "disconnect_mouse", &Workspace::disconnectMouse,
            "connect_keyboard", [](Workspace &ws, sol::object) {
                ws.connectKeyboard();
            },
            "disconnect_keyboard", &Workspace::disconnectKeyboard,
            "connect_controller", [](Workspace &ws, sol::variadic_args) { ws.connectController(); },
            "disconnect_controller", [](Workspace &ws, sol::variadic_args) { ws.disconnectController(); },
            "disconnect_all_controllers", [](Workspace &ws) { ws.disconnectController(); },
            "mouse_position", [](Workspace &ws) {
                return core::math::Vector3{ws.mouseX(), ws.mouseY(), 0.f};
            },
            // feed_mouse_move takes a delta; we track an absolute cursor, so it is applied
            // on top of the last known position.
            "feed_mouse_move", [](Workspace &ws, float dx, float dy) {
                ws.feedMousePosition(ws.mouseX() * ws.scale() + ws.screenX() + dx,
                                     ws.mouseY() * ws.scale() + ws.screenY() + dy);
            },
            "set_relative_mouse", [](Workspace &ws, sol::variadic_args) { ws.setRelativeMouse(true); },
            "feed_key_pressed", [](Workspace &ws, const core::Idstring &id) {
                ws.feedKeyPressed(id.raw_hash());
            },
            "feed_key_released", [](Workspace &ws, const core::Idstring &id) {
                ws.feedKeyReleased(id.raw_hash());
            },
            "feed_text", [](Workspace &ws, const std::string &text) { ws.feedEnterText(text); },
            "feed_button_pressed", [](Workspace &ws, sol::object, const core::Idstring &id) {
                ws.feedButtonPressed(id.raw_hash());
            },
            "feed_button_released", [](Workspace &ws, sol::object, const core::Idstring &id) {
                ws.feedButtonReleased(id.raw_hash());
            },
            "feed_axis", [](Workspace &ws, sol::object, float dx, float dy) { ws.feedAxis(dx, dy); },
            "mirror_x", [](Workspace &ws, sol::variadic_args va) {
                ws.setMirrorX(va.size() == 0 || va[0].get<bool>());
            },
            "mirror_y", [](Workspace &ws, sol::variadic_args va) {
                ws.setMirrorY(va.size() == 0 || va[0].get<bool>());
            },
            "screen_rect", [](Workspace &ws) { return ws.screenRect(); },
            // local_to_world(px, py) / world_to_local(vec): only meaningful for a linked or
            // object workspace, which is the only case Diesel defines them for either.
            "local_to_world", [](Workspace &ws, sol::object a, sol::variadic_args va) -> core::math::Vector3 {
                float px = 0.f, py = 0.f;
                if (a.is<core::math::Vector3>()) {
                    const auto v = a.as<core::math::Vector3>();
                    px = v.x; py = v.y;
                } else if (a.is<float>()) {
                    px = a.as<float>();
                    if (va.size() > 0) py = va[0].get<float>();
                }
                core::math::Vector3 out{0.f, 0.f, 0.f};
                ws.localToWorld(px, py, out);
                return out;
            },
            "world_to_local", [](Workspace &ws, const core::math::Vector3 &world) {
                float px = 0.f, py = 0.f;
                ws.worldToLocal(world, px, py);
                return core::math::Vector3{px, py, 0.f};
            },
            // screen_hull(camera) -> the four world corners of the panel. Diesel returns them
            // already projected to screen; the projection lives in the world_to_screen binding
            // above, so scripts that need pixels feed these through it.
            "screen_hull", [](sol::this_state ts, Workspace &ws) -> sol::table {
                sol::state_view l(ts);
                sol::table t = l.create_table();
                core::math::Vector3 corners[4];
                if (ws.worldCorners(corners))
                    for (int i = 0; i < 4; ++i) t[i + 1] = corners[i];
                return t;
            }
        );

        // ---- Gui ----
        lua.new_usertype<Gui>(
            "Gui",
            sol::no_constructor,
            // Script guards every use of a gui with the global alive(), which calls o:alive() —
            // BaseWidget and Workspace already answer it, Gui did not, so the call threw instead
            // of returning a boolean. It surfaced in InfamyCardGui:destroy, which opens with
            // `if not alive(self._new_gui) then return end` and so could not tear its card down.
            // A Gui handed out by Overlay:newgui() lives as long as the Overlay itself, so there
            // is nothing here that can die out from under a script.
            "alive", [](Gui &) { return true; },
            "create_screen_workspace", [](Gui &g, sol::variadic_args) { return g.createScreenWorkspace(); },
            "create_scaled_screen_workspace",
            [](Gui &g, sol::variadic_args) { return g.createScaledScreenWorkspace(); },
            // create_sub_screen_workspace(w, h, x, y, screen_width): a screen workspace
            // occupying a sub-rect of the screen instead of the whole of it (split screen,
            // the pause-menu side panels). Falls back to a full-screen one with no args.
            "create_sub_screen_workspace", [](Gui &g, sol::variadic_args va) {
                auto *ws = g.createScreenWorkspace();
                if (va.size() >= 4) {
                    const float w = va[0].get<float>(), h = va[1].get<float>();
                    const float x = va[2].get<float>(), y = va[3].get<float>();
                    const float sw = va.size() >= 5 ? va[4].get<float>() : w;
                    ws->setScreen(w, h, x, y, sw);
                }
                return ws;
            },
            // create_world_workspace(w, h, position, x_axis, y_axis): the same world-space
            // quad as a linked workspace, but pinned to a fixed transform instead of
            // following an object.
            "create_world_workspace", [](Gui &g, float w, float h, sol::variadic_args va) {
                auto *ws = g.createLinkedWorkspace(w, h);
                auto vec = [&](size_t i, core::math::Vector3 def) {
                    if (va.size() > i && va[i].is<core::math::Vector3>())
                        return va[i].get<core::math::Vector3>();
                    return def;
                };
                const core::math::Vector3 pos = vec(0, {0, 0, 0});
                const core::math::Vector3 xAxis = vec(1, {w, 0, 0});
                const core::math::Vector3 yAxis = vec(2, {0, 0, -h});
                ws->setLink(
                    [pos](core::math::Vector3 &p, core::math::Quaternion &r) -> bool {
                        p = pos;
                        r = core::math::Quaternion();
                        return true;
                    },
                    {0, 0, 0}, xAxis, yAxis, 0);
                return ws;
            },
            // create_linked_workspace(width, height, gui_object, offset, x_axis, y_axis):
            // a world-space panel anchored to a 3D object. Stores the link (object +
            // offset + the two edge axes) so the scene pass can map the panel onto the
            // quad; the object's live transform is read each frame via the callback.
            "create_linked_workspace", [](Gui &g, float w, float h, sol::variadic_args va) {
                auto* ws = g.createLinkedWorkspace(w, h);
                auto vec = [&](size_t i, core::math::Vector3 def) {
                    if (va.size() > i && va[i].is<core::math::Vector3>())
                        return va[i].get<core::math::Vector3>();
                    return def;
                };
                SceneNode* obj = (va.size() > 0 && va[0].is<SceneNode*>()) ? va[0].get<SceneNode*>() : nullptr;
                const core::math::Vector3 offset = vec(1, {0, 0, 0});
                const core::math::Vector3 xAxis  = vec(2, {w, 0, 0});
                const core::math::Vector3 yAxis  = vec(3, {0, 0, -h});
                if (obj) {
                    // Tie the link to the OWNING unit's lifetime: the gui_object is a node
                    // in some unit's tree (e.g. the infamy_card unit). That unit can be
                    // unloaded while this workspace still lives in the Scene gui, leaving
                    // obj dangling. Hold a weak_ptr to the unit and skip the draw once it
                    // expires — while the unit is alive its object tree (and obj) is valid.
                    std::weak_ptr<GameObject> owner;
                    for (auto& u : core::Scene::instance()->getUnits()) {
                        if (u.get() == obj || u->getObject(obj->getName()) == obj) {
                            owner = u;
                            break;
                        }
                    }
                    ws->setLink(
                        [obj, owner](core::math::Vector3& p, core::math::Quaternion& r) -> bool {
                            if (owner.expired()) return false; // owning unit unloaded
                            p = obj->getPosition();
                            r = obj->getRotation();
                            return true;
                        },
                        offset, xAxis, yAxis, 0);
                }
                return ws;
            },
            // create_object_workspace(x, y, gui_object, offset): a world-space workspace rendered on a
            // 3D object's gui surface (drill timer screens, editable signs). We anchor a linked
            // workspace to the object's live transform — Diesel derives the panel size from the
            // object's gui mesh; we use a default until that geometry is wired.
            "create_object_workspace", [](Gui &g, sol::variadic_args va) -> Workspace* {
                // create_object_workspace(x, y, gui_object, offset). The panel is stretched across
                // the gui object's OWN extent: `x` pixels span its local X, `y` its local Y, and
                // the object's local Z is the normal. Either size may be 0, meaning "derive me":
                // with both zero the width defaults to 1000 and the height follows the object's
                // aspect, which is exactly how TimerGui asks for a drill screen — it calls
                // create_object_workspace(0, 0, gui_object, Vector3(0,0,0)).
                float wantW = 0.f, wantH = 0.f;
                int nums = 0;
                SceneNode* obj = nullptr;
                core::math::Vector3 offset{0, 0, 0};
                for (auto a : va) {
                    if (a.get_type() == sol::type::number) {
                        const float v = static_cast<float>(a.as<double>());
                        if (nums == 0) wantW = v; else if (nums == 1) wantH = v;
                        ++nums;
                    } else if (!obj && a.is<SceneNode*>()) {
                        obj = a.as<SceneNode*>();
                    } else if (a.is<core::math::Vector3>()) {
                        offset = a.as<core::math::Vector3>();
                    }
                }

                // Fall back to the old fixed quad only when the object carries no geometry to
                // measure — a sized-from-nothing panel is still better than none.
                float w = wantW > 0.f ? wantW : 640.f;
                float h = wantH > 0.f ? wantH : 480.f;
                core::math::Vector3 bmin{0, 0, 0}, bmax{0, 0, 0};
                bool sized = false;

                std::weak_ptr<GameObject> owner;
                if (obj) {
                    for (auto& u : core::Scene::instance()->getUnits()) {
                        if (u.get() != obj && u->getObject(obj->getName()) != obj) continue;
                        owner = u;
                        if (u->objectBounds(obj, bmin, bmax)) {
                            const float ex = bmax.x - bmin.x;
                            const float ey = bmax.y - bmin.y;
                            if (ex > 1e-4f && ey > 1e-4f) {
                                if (wantW > 0.f)      w = wantW;
                                else if (wantH > 0.f) w = wantH * ex / ey;
                                else                  w = 1000.f;
                                h = w * ey / ex;
                                sized = true;
                            }
                        }
                        break;
                    }
                }

                auto* ws = g.createLinkedWorkspace(w, h);
                if (obj) {
                    // Axes span the measured extent, so one pixel maps to extent/size world units.
                    // Both stay POSITIVE and the origin sits at the box's MIN corner: the engine
                    // builds row0 = (extentX/w, 0, 0), row1 = (0, extentY/h, 0) and a translation of
                    // (unitsPerPixelX*offset.x - |min.x|, unitsPerPixelY*offset.y - |min.y|,
                    // offset.z). Guessing a downward Y and a top-left origin flipped the panel.
                    // Note the offset arrives in PIXELS and is scaled by units-per-pixel, not added
                    // as world units.
                    const float ex = bmax.x - bmin.x;
                    const float ey = bmax.y - bmin.y;
                    const core::math::Vector3 xAxis = sized ? core::math::Vector3{ex, 0, 0}
                                                            : core::math::Vector3{w, 0, 0};
                    const core::math::Vector3 yAxis = sized ? core::math::Vector3{0, ey, 0}
                                                            : core::math::Vector3{0, 0, -h};
                    // The engine's translation term is MINUS the distance from the box's min
                    // corner to the object's own origin (
                    // `offset.x*unitsPerPixel - |dot(origin - min, localX)|`). Our bounds are
                    // already in the node's frame, so that distance is |min.x| / |min.y|.
                    // Using `+min` instead only matched while min was negative; for a gui mesh
                    // whose box sits at positive local coordinates it put the panel 2*min off
                    // to the far side, sliding the screen contents past the visible edge.
                    const core::math::Vector3 origin = sized
                        ? core::math::Vector3{(ex / w) * offset.x - std::fabs(bmin.x),
                                              (ey / h) * offset.y - std::fabs(bmin.y),
                                              offset.z}
                        : offset;
                    ws->setLink(
                        [obj, owner](core::math::Vector3& p, core::math::Quaternion& r) -> bool {
                            const auto unit = owner.lock();
                            if (!unit) return false;                    // owning unit unloaded
                            // A world panel belongs to its unit's visual state. The mission hides a
                            // not-yet-placed drill with mission_disable_unit -> unit:set_enabled(false),
                            // and Drill has no on_unit_set_enabled to also stow the gui — Diesel simply
                            // stops drawing a disabled unit's workspace. Without this check the drill's
                            // screen kept hanging in the air before the player had placed anything.
                            // Gate on the UNIT only. The gui object is a locator, not geometry:
                            // gen_interactable_drill_small declares <object name="timer_gui"
                            // enabled="false"> because there is nothing to draw there, and nothing
                            // ever switches it on. Testing its visibility here meant the drill's
                            // screen could never render at all. The unit check is the one this
                            // block was written for — a not-yet-placed drill is hidden by
                            // mission_disable_unit -> set_enabled(false), and Diesel stops drawing
                            // a disabled unit's workspace. Panel visibility itself is TimerGui's
                            // job (it calls set_visible on its own gui).
                            if (!unit->isEnabled()) return false;
                            p = obj->getPosition();
                            r = obj->getRotation();
                            return true;
                        },
                        origin, xAxis, yAxis, 0);
                }
                return ws;
            },
            "destroy_workspace", [](Gui &g, sol::object ws) {
                if (ws.is<Workspace *>()) g.destroyWorkspace(ws.as<Workspace *>());
            },
            // Called during the setup swap teardown to drop every workspace at once.
            "destroy_all_workspaces", [](Gui &g) { g.reset(); }
        );

        // ---- Overlay ----
        lua.new_usertype<Overlay>(
            "Overlay",
            sol::no_constructor,
            "gui", &Overlay::gui,
            "newgui", &Overlay::newgui,
            "create_camera", &Overlay::createCamera,
            "delete_camera", [](Overlay &o, sol::object c) {
                if (c.is<render::Camera *>()) o.deleteCamera(c.as<render::Camera *>());
            }
        );

        lua["Overlay"] = &Overlay::instance();
    }
}
