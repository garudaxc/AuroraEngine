#pragma once

#include "IngestTypes.h"

#include <string>

namespace Aurora::Ingest
{

// Ingests a single source asset into options.libraryRoot/assets/<id>/ and returns its catalog entry & stats.
bool IngestSingleAsset(const std::filesystem::path& sourcePath, const IngestOptions& options,
    AssetCatalogEntry& outEntry, AssetIngestResult& outResult, std::string& error);

// Discovers and ingests one or more source assets under options.sourcePath and atomically updates catalog.json.
bool RunAssetIngestBatch(const IngestOptions& options, BatchIngestReport& outReport, std::string& error);

} // namespace Aurora::Ingest
