#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "MeshDescription.h"

// Each Max node has its own sparse material ID space, even inside a shared skeletal mesh.
using FWyLocalSlots = TMap<int32, FName>;
using FWyMeshSlotScopes = TMap<FString, FWyLocalSlots>;
extern const FName WyLocalFaceMaterialID;
extern const FName WyUnassignedMaterialSlot;

const FString& WySlotScopesText(UObject* Mesh);
FWyMeshSlotScopes WyLoadSlotScopes(UObject* Mesh);
void WyStoreSlotScopes(UObject* Mesh, const FWyMeshSlotScopes& Scopes);

struct FWyMeshSlotView
{
    struct FSlot
    {
        FName Display, Imported;
        FString Asset;
        bool LegacyPlaceholder;
    };
    TArray<FSlot> Slots;
    TMap<FPolygonGroupID, int32> Groups;
    // Only populated for source groups split into chunks with different overrides.
    TMap<FTriangleID, int32> FaceOverrides;
};

class FWyMeshSlotReader
{
  public:
    bool Step(UObject* Object, int32 Lod, const FMeshDescription& Description);
    FWyMeshSlotView View;

  private:
    enum class EPass
    {
        Slots,
        Sections,
        ChunkFaces,
        Groups,
        SourceFaces,
        Done
    };
    EPass Pass = EPass::Slots;
    int32 Index = 0, GroupOrdinal = 0;
    uint32 ChunkFace = 0;
    TMap<int32, int32> Remap;
    TSet<int32> SplitMaterials;
    TMap<FIntVector4, int32> Chunks;
    TMap<FPolygonGroupID, int32> SplitGroups;
    TMap<FName, int32> ImportedSlots, DisplaySlots;
};

FWyMeshSlotView WyMeshSlotView(UObject* Object, int32 Lod, const FMeshDescription& Description);
FString WyMaxMaterialSlotName(FName Display, const FString& AssetPackage, const FString& VehicleBase, const FString& VehicleName);
bool WyBakeSkeletalSectionOverrides(FMeshDescription& Description, const FWyMeshSlotView& View, FString& Why);

// Resolve faces from current editor section assignments and export only their local IDs.
class FWyReadSlotScope
{
public:
    FWyReadSlotScope(const FWyMeshSlotView& InView, const FWyLocalSlots* Source);
    int32 ReadFace(FTriangleID Triangle, FPolygonGroupID Group, int32 Original);
    TArray<TSharedPtr<FJsonValue>> ToJson(const FString& VehicleBase, const FString& VehicleName) const;

private:
    const FWyMeshSlotView& View;
    TMap<int32, int32> LocalToGlobal;
    TMap<int32, int32> GlobalToLocal;
    TSet<int32> EditorSlots, UsedIds;
    bool Managed = false;
    int32 NextFree = 0;
};
