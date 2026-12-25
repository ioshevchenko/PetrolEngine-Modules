#define _CRT_SECURE_NO_WARNINGS
#include "InventoryHandler.hpp"
#include <algorithm>
#include <cstdio>
#include <limits>

namespace network::steam {

    static InventoryHandler s_instance;
    InventoryHandler& inventoryHandler() { return s_instance; }

    // EResult -> the Diesel inventory error string, matching the original result-ready handler
    //. "" means success.
    static std::string resultErrorString(EResult r) {
        switch (r) {
            case k_EResultOK:                 return "";
            case k_EResultFail:               return "result_failed";       // 2
            case k_EResultInvalidParam:       return "invalid_request";     // 8
            case k_EResultServiceUnavailable: return "service_unavailable"; // 20
            case k_EResultLimitExceeded:      return "limit_exceeded";      // 25
            case k_EResultExpired:            return "result_expired";      // 27
            default:                          return "unknown_error";
        }
    }

    // Register the result-ready callback once, and kick off item-definition loading so
    // GetItemDefinitionProperty (item_slot/item_name/...) has data when items resolve.
    void InventoryHandler::ensureRegistered() {
        if (mInjected) return;
        if (mRegistered) return;
        if (!SteamInventory()) return;
        mCbResultReady.Register(this, &InventoryHandler::OnResultReady);
        SteamInventory()->LoadItemDefinitions();
        mRegistered = true;
    }

    void InventoryHandler::track(SteamInventoryResult_t handle, Pending pending, bool started) {
        if (!started || handle == k_SteamInventoryResultInvalid) {
            if (handle != k_SteamInventoryResultInvalid) destroyResult(handle);
            // The ISteamInventory call failed to even start — report a generic failure synchronously.
            if (pending.kind == Kind::Load && pending.load)        pending.load("result_failed", {});
            else if (pending.kind == Kind::Signature && pending.sig) pending.sig("result_failed", std::string());
            else if (pending.kind == Kind::Verify && pending.verify) pending.verify("result_failed", {});
            return;
        }
        mPending[handle] = std::move(pending);
        const EResult status = mInjected ? mBackend.status ? mBackend.status(handle) : k_EResultFail
            : SteamInventory() ? SteamInventory()->GetResultStatus(handle) : k_EResultFail;
        if (status != k_EResultPending) receiveResult(handle, status);
    }

    void InventoryHandler::destroyResult(SteamInventoryResult_t handle) {
        if (mInjected) { if (mBackend.destroy) mBackend.destroy(handle); }
        else if (SteamInventory()) SteamInventory()->DestroyResult(handle);
    }

    bool InventoryHandler::extractItems(SteamInventoryResult_t handle, std::vector<InventoryItem>& out) {
        if (mInjected) return mBackend.items && mBackend.items(handle, out);
        if (!SteamInventory()) return false;
        uint32 count = 0;
        if (!SteamInventory()->GetResultItems(handle, nullptr, &count) || count > 65536) return false;
        if (count == 0) return true;
        std::vector<SteamItemDetails_t> details(count);
        if (!SteamInventory()->GetResultItems(handle, details.data(), &count) || count > details.size()) return false;

        // Read an item-definition string property into `dst` (empty if absent), matching the original engine.
        auto defProp = [](int def, const char* name, std::string& dst) {
            char buf[2048]{};
            uint32 n = sizeof(buf);
            if (SteamInventory()->GetItemDefinitionProperty(def, name, buf, &n) && n <= sizeof(buf))
                dst.assign(buf, std::find(buf, buf + n, '\0'));
        };

        out.reserve(out.size() + count);
        for (uint32 i = 0; i < count; ++i) {
            InventoryItem item;
            item.instanceId = details[i].m_itemId;
            item.defId      = details[i].m_iDefinition;
            item.amount     = static_cast<int>(details[i].m_unQuantity);
            defProp(item.defId, "item_slot",   item.category);
            defProp(item.defId, "item_name",   item.entry);
            defProp(item.defId, "dsl_quality", item.quality);
            std::string bonus;
            defProp(item.defId, "dsl_bonus", bonus);
            item.bonus = (bonus == "true");
            out.push_back(std::move(item));
        }
        return true;
    }

    void InventoryHandler::OnResultReady(SteamInventoryResultReady_t* p) {
        if (!p) return;
        receiveResult(p->m_handle, p->m_result);
    }

    void InventoryHandler::receiveResult(SteamInventoryResult_t handle, EResult result) {
        if (result == k_EResultPending) return;
        auto it = mPending.find(handle);
        if (it == mPending.end()) return; // not a request we issued
        Pending pend = std::move(it->second);
        mPending.erase(it);

        std::string error = resultErrorString(result);
        const bool ok = error.empty();
        switch (pend.kind) {
            case Kind::Load: {
                std::vector<InventoryItem> items;
                if (ok && !extractItems(handle, items)) { error = "result_failed"; items.clear(); }
                destroyResult(handle);
                if (pend.load) pend.load(error, items);
                break;
            }
            case Kind::Signature: {
                std::string sig;
                std::string sigErr = error;
                if (ok && mInjected) {
                    if (!mBackend.serialize || !mBackend.serialize(handle, sig) || sig.empty()) {
                        sigErr = "result_failed"; sig.clear();
                    }
                } else if (ok && SteamInventory()) {
                    uint32 size = 0;
                    if (SteamInventory()->SerializeResult(handle, nullptr, &size) && size > 0 && size <= 4 * 1024 * 1024) {
                        sig.resize(size);
                        if (SteamInventory()->SerializeResult(handle, sig.data(), &size) && size <= sig.size() && size > 0)
                            sig.resize(size);
                        else { sigErr = "result_failed"; sig.clear(); }
                    } else sigErr = "result_failed";
                } else if (ok) sigErr = "service_unavailable";
                destroyResult(handle);
                if (pend.sig) pend.sig(sigErr, sig);
                break;
            }
            case Kind::Verify: {
                std::vector<InventoryItem> items;
                const bool ownerOk = ok && (mInjected ? mBackend.checkOwner && mBackend.checkOwner(handle, pend.expectedOwner)
                    : SteamInventory() && SteamInventory()->CheckResultSteamID(handle, CSteamID(pend.expectedOwner)));
                if (ok && !ownerOk) error = "invalid_steamid";
                else if (ok && !extractItems(handle, items)) { error = "result_failed"; items.clear(); }
                destroyResult(handle);
                if (pend.verify) pend.verify(error, error.empty() ? items : std::vector<InventoryItem>{});
                break;
            }
        }
    }

    void InventoryHandler::loadAll(InventoryLoadCb cb) {
        ensureRegistered();
        if (!mInjected && !SteamInventory()) { if (cb) cb("service_unavailable", {}); return; }
        SteamInventoryResult_t h = k_SteamInventoryResultInvalid;
        const bool started = mInjected ? mBackend.getAll && mBackend.getAll(&h) : SteamInventory()->GetAllItems(&h);
        Pending p; p.kind = Kind::Load; p.load = std::move(cb);
        track(h, std::move(p), started);
    }

    void InventoryHandler::createSignature(const std::vector<uint64>& instanceIds, SignatureCb cb) {
        ensureRegistered();
        if (instanceIds.empty()) { if (cb) cb("", std::string()); return; }
        if (!mInjected && !SteamInventory()) { if (cb) cb("service_unavailable", std::string()); return; }
        if (instanceIds.size() > 65536) { if (cb) cb("invalid_request", {}); return; }
        SteamInventoryResult_t h = k_SteamInventoryResultInvalid;
        std::vector<SteamItemInstanceID_t> ids(instanceIds.begin(), instanceIds.end());
        const bool started = mInjected ? mBackend.getById && mBackend.getById(&h, instanceIds)
            : SteamInventory()->GetItemsByID(&h, ids.data(), static_cast<uint32>(ids.size()));
        Pending p; p.kind = Kind::Signature; p.sig = std::move(cb);
        track(h, std::move(p), started);
    }

    bool InventoryHandler::parseSteamId(const std::string& text, uint64& out) {
        long long v = 0;
        if (std::sscanf(text.c_str(), "%lld", &v) != 1) return false;
        out = static_cast<uint64>(v);
        return true;
    }

    void InventoryHandler::verifySignature(const std::string& steamIdText, const std::string& data, VerifyCb cb) {
        ensureRegistered();
        uint64 expectedOwner = 0;
        if (!parseSteamId(steamIdText, expectedOwner)) { if (cb) cb("steamid_failed", {}); return; }
        if (data.empty() || data.size() > 4 * 1024 * 1024) { if (cb) cb("invalid_request", {}); return; }
        if (!mInjected && !SteamInventory()) { if (cb) cb("service_unavailable", {}); return; }
        SteamInventoryResult_t h = k_SteamInventoryResultInvalid;
        const bool started = mInjected ? mBackend.deserialize && mBackend.deserialize(&h, data)
            : SteamInventory()->DeserializeResult(&h, data.data(), static_cast<uint32>(data.size()), false);
        Pending p; p.kind = Kind::Verify; p.verify = std::move(cb); p.expectedOwner = expectedOwner;
        track(h, std::move(p), started);
    }

    void InventoryHandler::generateItems(const std::vector<int>& defIds, InventoryLoadCb cb) {
        ensureRegistered();
        if (!SteamInventory() || defIds.empty()) { if (cb) cb("invalid_request", {}); return; }
        SteamInventoryResult_t h = k_SteamInventoryResultInvalid;
        std::vector<SteamItemDef_t> defs(defIds.begin(), defIds.end());
        std::vector<uint32> qty(defs.size(), 1);
        const bool started = SteamInventory()->GenerateItems(&h, defs.data(), qty.data(), static_cast<uint32>(defs.size()));
        Pending p; p.kind = Kind::Load; p.load = std::move(cb);
        track(h, std::move(p), started);
    }

    void InventoryHandler::exchangeItems(const std::vector<uint64>& consumeInstanceIds, int outputDefId, InventoryLoadCb cb) {
        ensureRegistered();
        if (!SteamInventory()) { if (cb) cb("service_unavailable", {}); return; }
        SteamInventoryResult_t h = k_SteamInventoryResultInvalid;
        const SteamItemDef_t genDef = outputDefId;
        const uint32 genQty = 1;
        std::vector<SteamItemInstanceID_t> destroyIds(consumeInstanceIds.begin(), consumeInstanceIds.end());
        std::vector<uint32> destroyQty(destroyIds.size(), 1);
        const bool started = SteamInventory()->ExchangeItems(
            &h, &genDef, &genQty, 1,
            destroyIds.data(), destroyQty.data(), static_cast<uint32>(destroyIds.size()));
        Pending p; p.kind = Kind::Load; p.load = std::move(cb);
        track(h, std::move(p), started);
    }

    void InventoryHandler::addPromoItem(int defId, InventoryLoadCb cb) {
        ensureRegistered();
        if (!SteamInventory()) { if (cb) cb("service_unavailable", {}); return; }
        SteamInventoryResult_t h = k_SteamInventoryResultInvalid;
        const bool started = SteamInventory()->AddPromoItem(&h, defId);
        Pending p; p.kind = Kind::Load; p.load = std::move(cb);
        track(h, std::move(p), started);
    }

    void InventoryHandler::clear() {
        auto pending = std::move(mPending);
        mPending.clear();
        for (auto& [h, p] : pending) destroyResult(h);
        mCbResultReady.Unregister();
        mRegistered = false;
    }
}
