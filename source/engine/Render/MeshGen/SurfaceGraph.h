#pragma once
#include "Render/TextureGen/SurfacePlan.h"

namespace Aurora::MeshGen
{
struct ProceduralMaterialDesc;
// Material source and presets share a single CPU-only graph compiler.
void CompileSurface(const nlohmann::json& material, ProceduralMaterialDesc& desc);
nlohmann::json SurfaceSchema();
nlohmann::json MaterialVariant(const nlohmann::json& material, const std::string& name);
nlohmann::json ExpandSurfaceLayers(const nlohmann::json& surface, nlohmann::json& nodes);
void CheckFields(const nlohmann::json& doc,std::initializer_list<const char*> fields,const std::string& path);
float SurfaceNumber(const nlohmann::json& doc,const char* field,float fallback,float lo=0,float hi=1);
} // namespace Aurora::MeshGen
