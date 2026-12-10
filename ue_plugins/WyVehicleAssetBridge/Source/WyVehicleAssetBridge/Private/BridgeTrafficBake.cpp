#include "BridgeTrafficBake.h"

#include "BridgeAssets.h"
#include "BridgeTrafficAssembly.h"
#include "Editor/TransBuffer.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Misc/Change.h"
#include "Misc/PackageName.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "ScopedTransaction.h"
#include "SkeletalMeshCompiler.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"

#define LOCTEXT_NAMESPACE "WyTrafficBake"

namespace
{
struct FTrafficSection
{
    uint32 FirstIndex;
    uint32 NumTriangles;
    int32 MaterialIndex;
};

struct FTrafficLOD
{
    const FStaticMeshVertexBuffers* Vertices = nullptr;
    TArray<uint32> Indices;
    TArray<FTrafficSection> Sections;
};

int32 NumLODs(const FWyTrafficMeshPart& Part)
{
    if (Part.StaticMesh && Part.StaticMesh->GetRenderData())
        return Part.StaticMesh->GetRenderData()->LODResources.Num();
    if (Part.SkeletalMesh && Part.SkeletalMesh->GetResourceForRendering())
        return Part.SkeletalMesh->GetResourceForRendering()->LODRenderData.Num();
    return 0;
}

// Built buffers include auto-reduced LODs and have the source build scale applied.
// Skeletal render positions are in the reference pose, in body mesh space.
bool ReadLOD(const FWyTrafficMeshPart& Part, int32 RequestedLOD, FTrafficLOD& Out)
{
    for (int32 LOD = FMath::Min(RequestedLOD, NumLODs(Part) - 1); LOD >= 0; --LOD)
    {
        Out.Sections.Reset();
        if (Part.StaticMesh)
        {
            const auto& Source = Part.StaticMesh->GetRenderData()->LODResources[LOD];
            if (Source.IndexBuffer.GetArrayView().Num() == 0)
                continue;
            Out.Vertices = &Source.VertexBuffers;
            Source.IndexBuffer.GetCopy(Out.Indices);
            const auto& SectionInfo = Part.StaticMesh->GetSectionInfoMap();
            for (int32 Index = 0; Index < Source.Sections.Num(); ++Index)
            {
                const auto& Section = Source.Sections[Index];
                if (Section.NumTriangles)
                    Out.Sections.Add({Section.FirstIndex, Section.NumTriangles, SectionInfo.IsValidSection(LOD, Index)
                        ? SectionInfo.Get(LOD, Index).MaterialIndex : Section.MaterialIndex});
            }
        }
        else
        {
            const auto& Source = Part.SkeletalMesh->GetResourceForRendering()->LODRenderData[LOD];
            if (!Source.MultiSizeIndexContainer.IsIndexBufferValid())
                continue;
            Out.Vertices = &Source.StaticVertexBuffers;
            Source.MultiSizeIndexContainer.GetIndexBuffer(Out.Indices);
            const FSkeletalMeshLODInfo* Info = Part.SkeletalMesh->GetLODInfo(LOD);
            for (int32 Index = 0; Index < Source.RenderSections.Num(); ++Index)
            {
                const auto& Section = Source.RenderSections[Index];
                if (Section.IsValid())
                {
                    const int32 Override = Info && Info->LODMaterialMap.IsValidIndex(Index)
                        ? Info->LODMaterialMap[Index] : INDEX_NONE;
                    Out.Sections.Add({Section.BaseIndex, Section.NumTriangles,
                        Override != INDEX_NONE ? Override : int32(Section.MaterialIndex)});
                }
            }
        }
        const auto& Surface = Out.Vertices->StaticMeshVertexBuffer;
        if (!Out.Sections.IsEmpty() && !Out.Indices.IsEmpty() && Out.Vertices->PositionVertexBuffer.GetVertexData()
            && Surface.GetTangentData() && (!Surface.GetNumTexCoords() || Surface.GetTexCoordData()))
            return true;
    }
    return false;
}

// A slot can be overridden differently on two components using the same mesh.
int32 FindBakedMaterial(const FWyTrafficMeshPart& Part, int32 Slot, TArray<FStaticMaterial>& Materials)
{
    UMaterialInterface* Material = Part.Materials.IsValidIndex(Slot) ? Part.Materials[Slot] : nullptr;
    if (!Material && Part.StaticMesh && Part.StaticMesh->GetStaticMaterials().IsValidIndex(Slot))
        Material = Part.StaticMesh->GetStaticMaterials()[Slot].MaterialInterface;
    if (!Material && Part.SkeletalMesh && Part.SkeletalMesh->GetMaterials().IsValidIndex(Slot))
        Material = Part.SkeletalMesh->GetMaterials()[Slot].MaterialInterface;
    const int32 Found = Materials.IndexOfByPredicate([Material](const FStaticMaterial& M) { return M.MaterialInterface == Material; });
    if (Found != INDEX_NONE)
        return Found;
    const FString Base = Material ? Material->GetName() : TEXT("Default");
    FName Name(*Base);
    for (int32 Suffix = 1; Materials.ContainsByPredicate([Name](const FStaticMaterial& M) { return M.MaterialSlotName == Name; }); ++Suffix)
        Name = FName(*FString::Printf(TEXT("%s_%d"), *Base, Suffix));
    return Materials.Emplace(Material, Name, Name);
}

bool AppendPart(const FWyTrafficMeshPart& Part, int32 LOD, FMeshDescription& Mesh, TArray<FStaticMaterial>& Materials)
{
    FTrafficLOD Source;
    if (!ReadLOD(Part, LOD, Source))
        return false;
    const auto& Positions = Source.Vertices->PositionVertexBuffer;
    const auto& Surface = Source.Vertices->StaticMeshVertexBuffer;
    const auto& Colors = Source.Vertices->ColorVertexBuffer;
    FStaticMeshAttributes Attributes(Mesh);
    auto TargetPositions = Attributes.GetVertexPositions();
    auto Normals = Attributes.GetVertexInstanceNormals();
    auto Tangents = Attributes.GetVertexInstanceTangents();
    auto Signs = Attributes.GetVertexInstanceBinormalSigns();
    auto TargetColors = Attributes.GetVertexInstanceColors();
    auto UVs = Attributes.GetVertexInstanceUVs();
    const int32 Channels = Surface.GetNumTexCoords();
    UVs.SetNumChannels(FMath::Max(UVs.GetNumChannels(), Channels));

    const FMatrix Transform = Part.Transform.ToMatrixWithScale();
    const double Determinant = Transform.Determinant();
    if (Part.Transform.GetScale3D().GetAbsMin() <= UE_DOUBLE_SMALL_NUMBER || Part.Transform.ContainsNaN())
        return false;
    const bool bMirrored = Determinant < 0;
    const FMatrix NormalTransform = Transform.Inverse().GetTransposed();
    TArray<FVertexID> VertexIDs;
    VertexIDs.Init(FVertexID(INDEX_NONE), Positions.GetNumVertices());
    for (const auto& Section : Source.Sections)
    {
        const uint64 End = uint64(Section.FirstIndex) + uint64(Section.NumTriangles) * 3;
        if (End > uint64(Source.Indices.Num()))
            return false;
        const int32 Slot = FindBakedMaterial(Part, Section.MaterialIndex, Materials);
        const FPolygonGroupID Group(Slot);
        if (!Mesh.IsPolygonGroupValid(Group))
        {
            Mesh.CreatePolygonGroupWithID(Group);
            Attributes.GetPolygonGroupMaterialSlotNames()[Group] = Materials[Slot].ImportedMaterialSlotName;
        }
        for (uint32 First = Section.FirstIndex; First < End; First += 3)
        {
            FVertexInstanceID Corners[3];
            for (int32 Corner = 0; Corner < 3; ++Corner)
            {
                const uint32 I = Source.Indices[First + Corner];
                if (I >= Positions.GetNumVertices() || I >= Surface.GetNumVertices())
                    return false;
                FVertexID& Vertex = VertexIDs[I];
                if (Vertex == FVertexID(INDEX_NONE))
                {
                    Vertex = Mesh.CreateVertex();
                    TargetPositions[Vertex] = FVector3f(Part.Transform.TransformPosition(FVector(Positions.VertexPosition(I))));
                }
                const FVertexInstanceID Instance = Mesh.CreateVertexInstance(Vertex);
                const FVector4f Z = Surface.VertexTangentZ(I);
                Normals[Instance] = FVector3f(FVector(NormalTransform.TransformVector(FVector(Z.X, Z.Y, Z.Z))).GetSafeNormal());
                const FVector3f X(Surface.VertexTangentX(I));
                Tangents[Instance] = FVector3f(Part.Transform.TransformVector(FVector(X)).GetSafeNormal());
                Signs[Instance] = (Z.W < 0.f) != bMirrored ? -1.f : 1.f;
                TargetColors[Instance] = I < Colors.GetNumVertices() && Colors.GetVertexData()
                    ? FLinearColor(Colors.VertexColor(I)) : FLinearColor::White;
                for (int32 Channel = 0; Channel < Channels; ++Channel)
                    UVs.Set(Instance, Channel, Surface.GetVertexUV(I, Channel));
                Corners[bMirrored ? 2 - Corner : Corner] = Instance;
            }
            Mesh.CreateTriangle(Group, Corners);
        }
    }
    return true;
}

struct FTrafficBake
{
    FString PackageName;
    UStaticMesh* Asset = nullptr;
    bool bCreated = false;
    bool bWasPackageDirty = false;
    TArray<FMeshDescription> LODs;
    TArray<FStaticMaterial> Materials;
};

bool PrepareBake(const FString& PackageName, const TArray<FWyTrafficMeshPart>& Parts, bool bAllLODs,
                 FTrafficBake& Out, FText& Error)
{
    Out.PackageName = PackageName;
    UPackage* Package = FindPackage(nullptr, *PackageName);
    const bool bOnDisk = FPackageName::DoesPackageExist(PackageName);
    if (bOnDisk)
        Package = LoadPackage(nullptr, *PackageName, LOAD_None);
    if (Package)
        Package->FullyLoad();
    UObject* Existing = Package ? FindObjectFast<UObject>(Package, FName(*FPackageName::GetLongPackageAssetName(PackageName))) : nullptr;
    Out.Asset = Cast<UStaticMesh>(Existing);
    if ((Existing || bOnDisk) && !Out.Asset)
    {
        Error = FText::Format(LOCTEXT("BadTarget", "目标路径已被占用或无法读取静态网格体：{0}"), FText::FromString(PackageName));
        return false;
    }
    Out.bWasPackageDirty = Package && Package->IsDirty();

    TArray<UStaticMesh*> Statics;
    TArray<USkinnedAsset*> Skins;
    if (Out.Asset)
        Statics.Add(Out.Asset);
    for (const auto& Part : Parts)
    {
        if (Part.StaticMesh)
            Statics.AddUnique(Part.StaticMesh);
        if (Part.SkeletalMesh)
            Skins.AddUnique(Part.SkeletalMesh);
    }
    FStaticMeshCompilingManager::Get().FinishCompilation(Statics);
    FSkinnedAssetCompilingManager::Get().FinishCompilation(Skins);
    int32 Count = 1;
    if (bAllLODs)
        for (const auto& Part : Parts)
            Count = FMath::Max(Count, NumLODs(Part));
    if (Parts.IsEmpty())
    {
        Error = LOCTEXT("Empty", "没有可用于烘焙的网格体。");
        return false;
    }
    for (int32 LOD = 0; LOD < Count; ++LOD)
    {
        FMeshDescription& Mesh = Out.LODs.AddDefaulted_GetRef();
        FStaticMeshAttributes(Mesh).Register();
        for (const auto& Part : Parts)
        {
            const int32 Requested = bAllLODs ? LOD : 3;
            if (!AppendPart(Part, Requested, Mesh, Out.Materials))
            {
                const UObject* Source = Part.StaticMesh ? static_cast<UObject*>(Part.StaticMesh) : Part.SkeletalMesh;
                Error = FText::Format(LOCTEXT("InvalidLOD", "无法烘焙 {0} 的 LOD{1}，请检查网格数据和组件变换。"),
                    FText::FromString(GetPathNameSafe(Source)), FText::AsNumber(Requested));
                return false;
            }
        }
    }
    return true;
}

void WriteBake(FTrafficBake& Bake)
{
    UStaticMesh* Asset = Bake.Asset;
    // A pre-existing destination may have separate high-resolution geometry or
    // Nanite assembly parts. Regenerate from the baked mesh on Nanite platforms too.
    if (Asset->IsHiResMeshDescriptionValid())
    {
        Asset->ModifyHiResMeshDescription();
        Asset->ClearHiResMeshDescription();
        Asset->CommitHiResMeshDescription();
        Asset->GetHiResSourceModel().SourceImportFilename.Empty();
    }
    if (Asset->GetNaniteSettings().NaniteAssemblyData.IsValid())
        Asset->GetNaniteSettings().NaniteAssemblyData = {};
    if (!Asset->GetLODGroup().IsNone())
        Asset->SetLODGroup(NAME_None, false, false);
    Asset->SetNumSourceModels(Bake.LODs.Num());
    Asset->GetStaticMaterials() = Bake.Materials;
    Asset->GetSectionInfoMap().Clear();
    Asset->GetOriginalSectionInfoMap().Clear();
    Asset->SetAutoComputeLODScreenSize(true);
    for (int32 LOD = 0; LOD < Bake.LODs.Num(); ++LOD)
    {
        auto& Model = Asset->GetSourceModel(LOD);
        Model.ReductionSettings = FMeshReductionSettings();
        Model.ReductionSettings.BaseLODModel = LOD;
        Model.BuildSettings = FMeshBuildSettings();
        Model.BuildSettings.bRecomputeNormals = false;
        Model.BuildSettings.bRecomputeTangents = false;
        Model.BuildSettings.bGenerateLightmapUVs = false;
        // A coarser LOD can omit slots. UE addresses sections consecutively per LOD.
        int32 SectionIndex = 0;
        for (FPolygonGroupID Group : Bake.LODs[LOD].PolygonGroups().GetElementIDs())
        {
            const FMeshSectionInfo Info(Group.GetValue());
            Asset->GetSectionInfoMap().Set(LOD, SectionIndex, Info);
            Asset->GetOriginalSectionInfoMap().Set(LOD, SectionIndex++, Info);
        }
        Asset->CreateMeshDescription(LOD, MoveTemp(Bake.LODs[LOD]));
        Asset->CommitMeshDescription(LOD);
    }
    Asset->PostEditChange();
    TArray<UStaticMesh*> Compiling = {Asset};
    FStaticMeshCompilingManager::Get().FinishCompilation(Compiling);
    Asset->MarkPackageDirty();
}

// UE transacts the LOD bulk data, but the editor bounds cache is populated by
// CommitMeshDescription. Refresh it before PostEditUndo rebuilds the mesh.
class FRefreshTrafficBounds final : public FCommandChange
{
public:
    explicit FRefreshTrafficBounds(bool bInOnRedo) : bOnRedo(bInOnRedo) {}
    void Apply(UObject* Object) override { if (bOnRedo) Refresh(CastChecked<UStaticMesh>(Object)); }
    void Revert(UObject* Object) override { if (!bOnRedo) Refresh(CastChecked<UStaticMesh>(Object)); }
    FString ToString() const override { return TEXT("Refresh traffic mesh bounds"); }

private:
    bool bOnRedo;
    static void Refresh(UStaticMesh* Mesh)
    {
        if (Mesh->GetMeshDescription(0))
        {
            UStaticMesh::FCommitMeshDescriptionParams Params;
            Params.bMarkPackageDirty = false;
            Params.bUseHashAsGuid = true;
            Mesh->CommitMeshDescription(0, Params);
        }
    }
};

void CommitBakes(TArrayView<FTrafficBake> Bakes, const FText& TransactionName)
{
    // Newly created assets participate as complete objects. Build before the transaction
    // so Undo/Redo can move them out of/into their packages with the full render data.
    for (auto& Bake : Bakes)
    {
        if (!Bake.Asset)
        {
            UPackage* Package = CreatePackage(*Bake.PackageName);
            Bake.Asset = NewObject<UStaticMesh>(Package, FName(*FPackageName::GetLongPackageAssetName(Bake.PackageName)),
                RF_Public | RF_Standalone | RF_Transactional);
            Bake.bCreated = true;
            WriteBake(Bake);
        }
    }
    FScopedTransaction Transaction(TransactionName);
    for (auto& Bake : Bakes)
    {
        if (Bake.bCreated)
            WyRegisterCreatedAsset(Bake.Asset, Bake.bWasPackageDirty);
        else
        {
            Bake.Asset->SetFlags(RF_Transactional);
            Bake.Asset->Modify();
            // UE replays records backwards for Undo and forwards for Redo.
            // Both callbacks need the restored bulk geometry in place first.
            if (GUndo)
                GUndo->StoreUndo(Bake.Asset, MakeUnique<FRefreshTrafficBounds>(false));
            Bake.Asset->ModifyAllMeshDescriptions();
            WriteBake(Bake);
            if (GUndo)
                GUndo->StoreUndo(Bake.Asset, MakeUnique<FRefreshTrafficBounds>(true));
        }
    }
}
}

bool WyBakeTrafficProxy(const FWyTrafficPaths& Paths, FText& Error)
{
    TArray<FWyTrafficMeshPart> Parts;
    FTrafficBake Bake;
    if (!WyGatherTrafficProxy(Paths, Parts, Error) || !PrepareBake(Paths.ProxyPackage, Parts, false, Bake, Error))
        return false;
    CommitBakes(MakeArrayView(&Bake, 1), LOCTEXT("BakeProxy", "烘焙交通车辆代理网格体"));
    return true;
}

bool WyBakeTrafficWheels(const FWyTrafficPaths& Paths, FText& Error)
{
    TArray<FWyTrafficMeshPart> Front, Rear;
    FTrafficBake Bakes[2];
    if (!WyGatherTrafficWheels(Paths, Front, Rear, Error)
        || !PrepareBake(Paths.FrontWheelPackage, Front, true, Bakes[0], Error)
        || !PrepareBake(Paths.RearWheelPackage, Rear, true, Bakes[1], Error))
        return false;
    CommitBakes(Bakes, LOCTEXT("BakeWheels", "烘焙交通车辆前后轮网格体"));
    return true;
}

#undef LOCTEXT_NAMESPACE
