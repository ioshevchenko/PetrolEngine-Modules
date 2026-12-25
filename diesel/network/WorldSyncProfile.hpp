#pragma once
#include "diesel/network/WorldSyncCodec.hpp"

namespace network::rpc::worldsync {

    // Every version-dependent constant of the worldsync blob, grouped so a second Diesel
    // target is a data change (a new profile) rather than a logic rewrite. Only DIESEL_2X
    // is populated for now.
    struct WorldSyncProfile {
        QuantRange pos;         // element position, cm
        QuantRange linvel;      // element linear velocity, cm/s
        QuantRange angvel;      // element angular velocity, rad/s
        QuantRange quatComp;    // smallest-three component range
        int32_t spawnIndexMin, spawnIndexMax;   // historical name: 12-bit RPC network id
        int32_t extIdMin, extIdMax;             // historical name: 21-bit global GameObject slot/key id
        // 3.0 (x64) blob layout: [u32 string table offset][u32 count][units][Lua value] + string
        // table; per-unit record carries the 12 B spawn position + 16 B spawn rotation before the
        // bit block, and the per-unit tail is a Lua value (not scriptdata). x64.
        bool v3Layout = false;
        // Highest network id the allocator hands out (2.x 4094; 3.0 round-robin % 0x1FFE -> 8189).
        int32_t maxAllocatedNetworkId = 4094;
        bool roundRobinNetworkIds = false;
    };

    inline constexpr WorldSyncProfile DIESEL_2X{
        /*pos*/      POS,        // {-100000,100000,1}  -> 18b
        /*linvel*/   ROT1,       // {-10000,10000,10}   -> 11b
        /*angvel*/   ROT2,       // {-40,40,0.1}        -> 10b
        /*quatComp*/ QUAT_COMP,  // {-0.72,0.72,1.44/255} -> 8b/comp
        /*spawnIndexMin/Max*/ -1, 4094,   // -> 12b
        /*extIdMin/Max*/ -1, 1048576,     // -> 21b
    };

    // Diesel 3.0 (64-bit) profile. The pos/linvel/angvel/quat ranges equal the 2.x values; the network
    // id range is -1..8190 (13 b) and the slot id -1..0x2000000 (26 b).
    inline constexpr WorldSyncProfile DIESEL_3X{
        /*pos*/      POS,
        /*linvel*/   ROT1,
        /*angvel*/   ROT2,
        /*quatComp*/ QUAT_COMP,
        /*spawnIndexMin/Max*/ -1, 8190,      // -> 13b
        /*extIdMin/Max*/ -1, 33554432,       // -> 26b
        /*v3Layout*/ true,
        /*maxAllocatedNetworkId*/ 8189,      // (id+1) % 0x1FFE
        /*roundRobinNetworkIds*/ true,
    };

    // Pick the profile for the running Diesel engine version. The caller passes the detected
    // package format (Bundle => 2.x => DIESEL_2X, Crate => 3.0 => DIESEL_3X) so this header stays
    // free of any package-manager dependency. Host and client each select by their OWN version;
    // two peers of the same build therefore agree on the wire dialect automatically.
    inline constexpr const WorldSyncProfile& selectProfile(bool isCrate) {
        return isCrate ? DIESEL_3X : DIESEL_2X;
    }

}
