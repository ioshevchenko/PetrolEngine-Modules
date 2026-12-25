#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "steam_api.h"

namespace network::steam {

    // One tradable item, built exactly like the original Diesel list builder: every
    // field comes from the Steam item-DEFINITION properties, not from tweak_data.economy. The Lua's
    // inventory_repair_list is only a fallback for when these are empty.
    struct InventoryItem {
        uint64      instanceId = 0;   // SteamItemDetails_t::m_itemId
        int         defId      = 0;   // SteamItemDetails_t::m_iDefinition
        int         amount     = 1;   // SteamItemDetails_t::m_unQuantity
        std::string category;         // GetItemDefinitionProperty(def, "item_slot")
        std::string entry;            // GetItemDefinitionProperty(def, "item_name")
        std::string quality;          // GetItemDefinitionProperty(def, "dsl_quality")
        bool        bonus = false;    // GetItemDefinitionProperty(def, "dsl_bonus") == "true"
    };

    // error is "" on success, otherwise the Diesel result-error string:
    // result_failed / invalid_request / service_unavailable / limit_exceeded / result_expired / unknown_error.
    using InventoryLoadCb = std::function<void(const std::string& error, const std::vector<InventoryItem>&)>;
    using SignatureCb     = std::function<void(const std::string& error, const std::string& signature)>;
    // error is "" on success. Native error callbacks carry ONLY the error string (the binding
    // drops the items argument for them); on success the items are the peer's outfit.
    // Verify-specific errors: "steamid_failed" (steam id text does not parse with %lld, 6A66F0)
    // and "invalid_steamid" (CheckResultSteamID mismatch, 6780A0) besides the result-error strings.
    using VerifyCb        = std::function<void(const std::string& error, const std::vector<InventoryItem>&)>;

    // Thin async wrapper over ISteamInventory. Every ISteamInventory call yields a
    // SteamInventoryResult_t that becomes ready on a later frame (SteamInventoryResultReady_t),
    // so each request stashes its completion callback keyed by the result handle and dispatches it
    // when the matching result fires. Replaces the deliberate Lua-side inventory stubs.
    class InventoryHandler {
    public:
        struct Backend {
            std::function<bool(SteamInventoryResult_t*)> getAll;
            std::function<bool(SteamInventoryResult_t*, const std::vector<uint64>&)> getById;
            std::function<bool(SteamInventoryResult_t*, const std::string&)> deserialize;
            std::function<EResult(SteamInventoryResult_t)> status;
            std::function<bool(SteamInventoryResult_t, uint64)> checkOwner;
            std::function<bool(SteamInventoryResult_t, std::vector<InventoryItem>&)> items;
            std::function<bool(SteamInventoryResult_t, std::string&)> serialize;
            std::function<void(SteamInventoryResult_t)> destroy;
        };
        InventoryHandler() = default;
        explicit InventoryHandler(Backend backend) : mBackend(std::move(backend)), mInjected(true) {}
        ~InventoryHandler() { clear(); }
        InventoryHandler(const InventoryHandler&) = delete;
        InventoryHandler& operator=(const InventoryHandler&) = delete;
        void receiveResult(SteamInventoryResult_t handle, EResult result);
        // GetAllItems -> cb(ok, items). The full tradable inventory of the logged-in user.
        void loadAll(InventoryLoadCb cb);

        // Build a Steam result from `instanceIds` (the equipped tradable outfit) and SerializeResult
        // it into a signed blob -> cb(ok, signature). Empty id list yields an empty signature.
        void createSignature(const std::vector<uint64>& instanceIds, SignatureCb cb);

        // `steamIdText` is a decimal string parsed with sscanf("%lld"); no IsValid()
        // check. DeserializeResult the peer's signed blob, require CheckResultSteamID to match,
        // then extract its items -> cb(error, items).
        void verifySignature(const std::string& steamIdText, const std::string& data, VerifyCb cb);

        // sscanf("%lld") semantics (a numeric prefix is accepted). False if nothing parses.
        static bool parseSteamId(const std::string& text, uint64& out);

        // Drop a reward set (GenerateItems of `defIds`) -> cb(ok, items).
        void generateItems(const std::vector<int>& defIds, InventoryLoadCb cb);

        // Exchange `consumeInstanceIds` for one unit of `outputDefId` (open/unlock a safe) -> cb(ok, items).
        void exchangeItems(const std::vector<uint64>& consumeInstanceIds, int outputDefId, InventoryLoadCb cb);

        // Add a non-tradable promo item by definition (DLC ownership grants) -> cb(ok, items).
        void addPromoItem(int defId, InventoryLoadCb cb);

        // Drop every pending sol-backed callback before the Lua state is torn down.
        void clear();

    private:
        enum class Kind { Load, Signature, Verify };
        struct Pending {
            Kind            kind = Kind::Load;
            InventoryLoadCb load;
            SignatureCb     sig;
            VerifyCb        verify;
            uint64          expectedOwner = 0;
        };

        std::unordered_map<SteamInventoryResult_t, Pending> mPending;
        bool mRegistered = false;
        Backend mBackend;
        bool mInjected = false;

        void ensureRegistered();
        void track(SteamInventoryResult_t handle, Pending pending, bool started);
        bool extractItems(SteamInventoryResult_t handle, std::vector<InventoryItem>& out);
        void destroyResult(SteamInventoryResult_t handle);

        STEAM_CALLBACK_MANUAL(InventoryHandler, OnResultReady, SteamInventoryResultReady_t, mCbResultReady);
    };

    InventoryHandler& inventoryHandler();
}
