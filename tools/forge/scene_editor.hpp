#pragma once

#include "moonlite/core/error.hpp"
#include "moonlite/core/hash.hpp"
#include "moonlite/editor/editor_core.hpp"
#include "moonlite/runtime/material_asset.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace moonlite::forge {

struct CdcChunkInfo {
    uint64_t offset{0};
    uint64_t size{0};
    Hash256 blake3{};
};

struct PublishBundleResult {
    std::string gpak_path;
    std::string manifest_path;
    uint32_t gpak_chunks{0};
    uint32_t fastcdc_chunks{0};
    uint64_t total_bytes{0};
    Hash256 gpak_blake3{};
    std::string integrity;
};

// FastCDC content-defined chunking (4KB min, 16KB avg, 64KB max)
std::vector<CdcChunkInfo> fastcdc_split(std::span<const std::byte> data,
                                        uint32_t min_sz = 4096,
                                        uint32_t avg_sz = 16384,
                                        uint32_t max_sz = 65536) noexcept;

// Pack & publish a project directory into a Zstd .gpak + FastCDC delta chunks + publish_manifest.json (with SRI hash)
Result<PublishBundleResult> publish_gpak_bundle(std::string_view project_dir,
                                                std::string_view out_dir,
                                                std::string_view entry_module = "main") noexcept;

// Backwards-compatible Forge aliases: the portable editor core now lives in
// tools/editor_core (moonlite::editor) and is shared with the Emscripten studio worker.
using MaterialAssetDoc = moonlite::MaterialAssetDoc;
using SceneDocument = moonlite::editor::SceneDocument;
using PlayModeSession = moonlite::editor::PlayModeSession;
using UndoCommand = moonlite::editor::UndoCommand;
using SetTransformCommand = moonlite::editor::SetTransformCommand;
using UndoHistory = moonlite::editor::UndoHistory;
using SetMaterialCommand = moonlite::editor::SetMaterialCommand;
using SetLightCommand = moonlite::editor::SetLightCommand;
using GizmoMode = moonlite::editor::GizmoMode;
using GizmoAxis = moonlite::editor::GizmoAxis;
using EditorEntityRow = moonlite::editor::EditorEntityRow;
using InspectorSnapshot = moonlite::editor::InspectorSnapshot;
using EditorSession = moonlite::editor::EditorSession;

} // namespace moonlite::forge
