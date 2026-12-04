# engine/systems/world (layer 3)

The world scene state in x64 (card 861): EnTT-backed ECS registry (`WorldRegistry`) using 32-bit generational
handles matching `wxl::host::protocol::Handle` (20-bit index + 12-bit generation, `0` strictly null), core scene
components (`Transform`, `LocalBounds`, `WorldBounds`, `Attachment`, `Visibility`, `AssetRef`, `PointLight`,
`AnimProxy`), depth-ordered parent→child transform propagation, batched x86→x64 `EntityCommand` ingestion, and
64-byte aligned `BoundsSoA` arrays ready for SIMD frustum/shadow culling (#862).

Note: high-count static micro-elements (`CDetailDoodad` grass blades, ADT terrain chunks, individual particles)
are intentionally kept outside the ECS in per-tile / per-emitter GPU pools rather than individual entities.
