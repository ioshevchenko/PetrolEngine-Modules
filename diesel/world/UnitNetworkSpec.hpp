#ifndef PETROLENGINE_UNITNETWORKSPEC_HPP
#define PETROLENGINE_UNITNETWORKSPEC_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "core/XmlReader.hpp"

// A .unit file's <network> element. Diesel uses this to decide how
// the unit is replicated in co-op:
//  - `sync`: the replication mode string ("spawn", "bodies", "client", "husk", "chl", ...).
//    "spawn" units are placed once and not kept in sync afterward; "client"/"husk" pairs are the
//    player-character swap below.
//  - `remote_unit`: on a LOCAL player character, the path of a lightweight stand-in ("husk") unit
//    to spawn on REMOTE clients instead of the full character (e.g. the criminal characters'
//    `*_husk` units) — bandwidth/cost reduction for bodies other clients only need to see, not
//    simulate.
//  - `sync_position` / `sync_rotation`: per-unit opt-out of the generic transform sync. Absent
//    means "sync normally" (true); the corpus only ever writes them as "false", alongside
//    `remote_unit`, on characters whose movement is driven by the mover/animation locally on each
//    client rather than by position replication.
struct UnitNetworkSpec {
    std::string sync;
    std::string remoteUnit;     // empty = none declared
    bool syncPosition = true;
    bool syncRotation = true;
};

// Parse a <network> element. std::nullopt when the node is invalid/absent — most units (the
// overwhelming majority of the 26029-file corpus) declare no <network> at all, which is distinct
// from declaring an empty one.
std::optional<UnitNetworkSpec> parseUnitNetwork(const core::xml::XmlNode& networkNode);

// The <network> block of a whole .unit file (text XML on 2.x bundles, cooked scriptdata in 3.0
// crates). For callers that need it before the unit is spawned.
std::optional<UnitNetworkSpec> parseUnitNetworkFromUnitFile(std::span<const uint8_t> unitFile);

// PackageManager:unit_data():network_sync() — the <network sync> mode, "none" when the unit
// declares no <network> (the parser's enum 0).
std::string unitNetworkSyncMode(const std::optional<UnitNetworkSpec>& spec);

#endif
