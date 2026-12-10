#include "BridgeMeshSlots.h"
#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMesh.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "StaticMeshAttributes.h"
#include "SkeletalMeshAttributes.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

const FName WyLocalFaceMaterialID(TEXT("WyVehicleLocalMaterialID"));
const FName WyUnassignedMaterialSlot(TEXT("WyVehicle_Unassigned"));
static const TCHAR* ScopeKey = TEXT("WyVehicleMaterialSlotsV1");

const FString& WySlotScopesText(UObject* Mesh)
{
    return Mesh->GetOutermost()->GetMetaData().GetValue(Mesh, ScopeKey);
}

FWyMeshSlotScopes WyLoadSlotScopes(UObject* Mesh)
{
    FWyMeshSlotScopes Result;
    const FString& Text = WySlotScopesText(Mesh);
    TSharedPtr<FJsonObject> Root;
    if (Text.IsEmpty() || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root)
        return Result;
    for (const auto& Scope : Root->Values)
    {
        const TSharedPtr<FJsonObject>* Rows = nullptr;
        if (!Scope.Value->TryGetObject(Rows))
            continue;
        auto& Map = Result.Add(FString(*Scope.Key));
        for (const auto& Row : (*Rows)->Values)
        {
            FString Slot;
            if (Row.Value->TryGetString(Slot))
                Map.Add(FCString::Atoi(*Row.Key), FName(*Slot));
        }
    }
    return Result;
}

void WyStoreSlotScopes(UObject* Mesh, const FWyMeshSlotScopes& Scopes)
{
    auto& Meta = Mesh->GetOutermost()->GetMetaData();
    if (Scopes.IsEmpty())
    {
        Meta.RemoveValue(Mesh, ScopeKey);
        return;
    }
    auto Root = MakeShared<FJsonObject>();
    for (const auto& Scope : Scopes)
    {
        auto Obj = MakeShared<FJsonObject>();
        for (const auto& Row : Scope.Value)
            Obj->SetStringField(FString::FromInt(Row.Key), Row.Value.ToString());
        Root->SetObjectField(Scope.Key, Obj);
    }
    FString Text;
    FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Text));
    Meta.SetValue(Mesh, ScopeKey, *Text);
}

// Bone limits can split one source material into multiple render sections.
// Vertex order may change in a build; the imported vertex triplet survives.
static FIntVector4 TriangleKey(int32 Material, int32 A, int32 B, int32 C)
{
    if (A > B) Swap(A, B);
    if (B > C) Swap(B, C);
    if (A > B) Swap(A, B);
    return {Material, A, B, C};
}

bool FWyMeshSlotReader::Step(UObject* Object, int32 Lod, const FMeshDescription& Description)
{
    auto* Static = Cast<UStaticMesh>(Object);
    auto* Skin = Cast<USkeletalMesh>(Object);
    const auto* Info = Skin ? Skin->GetLODInfo(Lod) : nullptr;
    const auto* Model = Skin ? Skin->GetImportedModel() : nullptr;
    const auto* Imported = Info && Model && Model->LODModels.IsValidIndex(Lod) ? &Model->LODModels[Lod] : nullptr;
    auto Actual = [&](int32 I) {
        return Info->LODMaterialMap.IsValidIndex(I) && View.Slots.IsValidIndex(Info->LODMaterialMap[I])
                   ? Info->LODMaterialMap[I]
                   : int32(Imported->Sections[I].MaterialIndex);
    };
    auto AddSlot = [&](const auto& S) {
        const FName ImportedName =
            S.ImportedMaterialSlotName.IsNone() ? S.MaterialSlotName : S.ImportedMaterialSlotName;
        FString Path = S.MaterialInterface ? S.MaterialInterface->GetOutermost()->GetName() : FString();
        const FString OldName = FString::Printf(TEXT("Material_%d"), View.Slots.Num());
        const bool Placeholder = !S.MaterialInterface &&
                                 S.MaterialSlotName.ToString().Equals(OldName, ESearchCase::CaseSensitive) &&
                                 S.ImportedMaterialSlotName.ToString().Equals(OldName, ESearchCase::CaseSensitive);
        const int32 Number = View.Slots.Add({S.MaterialSlotName, ImportedName, MoveTemp(Path), Placeholder});
        ImportedSlots.FindOrAdd(ImportedName, Number);
        DisplaySlots.FindOrAdd(S.MaterialSlotName, Number);
    };
    auto Next = [&](EPass P) {
        Pass = P;
        Index = 0;
    };
    for (int32 Work = 0; Work < 256; ++Work)
    {
        switch (Pass)
        {
        case EPass::Slots:
            if (Static && Static->GetStaticMaterials().IsValidIndex(Index))
                AddSlot(Static->GetStaticMaterials()[Index++]);
            else if (Skin && Skin->GetMaterials().IsValidIndex(Index))
                AddSlot(Skin->GetMaterials()[Index++]);
            else
                Next(EPass::Sections);
            break;
        case EPass::Sections:
            if (Imported && Imported->Sections.IsValidIndex(Index))
            {
                const int32 Source = Imported->Sections[Index].MaterialIndex, Target = Actual(Index++);
                if (const int32* Existing = Remap.Find(Source); Existing && *Existing != Target)
                    SplitMaterials.Add(Source);
                Remap.Add(Source, Target);
            }
            else
                Next(EPass::ChunkFaces);
            break;
        case EPass::ChunkFaces: {
            if (!Imported || SplitMaterials.IsEmpty() || !Imported->Sections.IsValidIndex(Index))
            {
                Next(EPass::Groups);
                break;
            }
            const auto& Section = Imported->Sections[Index];
            if (!SplitMaterials.Contains(Section.MaterialIndex) || ChunkFace >= Section.NumTriangles)
            {
                ++Index;
                ChunkFace = 0;
                break;
            }
            const int32 First = Section.BaseIndex + 3 * ChunkFace++;
            if (!Imported->IndexBuffer.IsValidIndex(First + 2))
                break;
            FIntVector V = FIntVector::ZeroValue;
            bool Valid = true;
            for (int32 K = 0; K < 3; ++K)
            {
                const int32 RV = Imported->IndexBuffer[First + K];
                if (!Imported->MeshToImportVertexMap.IsValidIndex(RV))
                {
                    Valid = false;
                    break;
                }
                V[K] = Imported->MeshToImportVertexMap[RV];
            }
            if (Valid)
            {
                const int32 Target = Actual(Index);
                int32& T = Chunks.FindOrAdd(TriangleKey(Section.MaterialIndex, V.X, V.Y, V.Z), Target);
                if (T != Target)
                    T = INDEX_NONE;
            }
            break;
        }
        case EPass::Groups: {
            if (Index >= Description.PolygonGroups().GetArraySize())
            {
                Next(EPass::SourceFaces);
                break;
            }
            const FPolygonGroupID Group(Index++);
            if (!Description.IsPolygonGroupValid(Group) ||
                (!Static && Description.GetNumPolygonGroupTriangles(Group) == 0))
                break;
            const FName Name = FStaticMeshConstAttributes(Description).GetPolygonGroupMaterialSlotNames()[Group];
            const int32* Slot = ImportedSlots.Find(Name);
            if (!Slot)
                Slot = DisplaySlots.Find(Name);
            int32 Material = Slot ? *Slot : (View.Slots.IsValidIndex(Group.GetValue()) ? Group.GetValue() : INDEX_NONE);
            // Above LOD0 the skeletal builder uses the polygon group index before editor overrides.
            if (Skin && Lod > 0)
                Material = Group.GetValue();
            if (Static)
                Material = Static->GetSectionInfoMap().Get(Lod, GroupOrdinal).MaterialIndex;
            else if (SplitMaterials.Contains(Material))
                SplitGroups.Add(Group, Material);
            else if (const int32* Target = Remap.Find(Material))
                Material = *Target;
            View.Groups.Add(Group, Material);
            ++GroupOrdinal;
            break;
        }
        case EPass::SourceFaces: {
            if (SplitGroups.IsEmpty() || Index >= Description.Triangles().GetArraySize())
            {
                Next(EPass::Done);
                break;
            }
            const FTriangleID Face(Index++);
            if (!Description.IsTriangleValid(Face))
                break;
            const int32* Material = SplitGroups.Find(Description.GetTrianglePolygonGroup(Face));
            if (!Material)
                break;
            const auto Import =
                Description.VertexAttributes().GetAttributesRef<int32>(MeshAttribute::Vertex::ImportPointIndex);
            auto Raw = [&](FVertexID V) {
                return Import.IsValid() && Import[V] != INDEX_NONE ? Import[V] : V.GetValue();
            };
            const auto V = Description.GetTriangleVertices(Face);
            const auto* Target = Chunks.Find(TriangleKey(*Material, Raw(V[0]), Raw(V[1]), Raw(V[2])));
            View.FaceOverrides.Add(Face, Target ? *Target : INDEX_NONE);
            break;
        }
        case EPass::Done:
            return true;
        }
    }
    return Pass == EPass::Done;
}

FWyMeshSlotView WyMeshSlotView(UObject* Object, int32 Lod, const FMeshDescription& Description)
{
    FWyMeshSlotReader Reader;
    while (!Reader.Step(Object, Lod, Description))
    {
    }
    return MoveTemp(Reader.View);
}

bool WyBakeSkeletalSectionOverrides(FMeshDescription& Description, const FWyMeshSlotView& View, FString& Why)
{
    auto Names = FStaticMeshAttributes(Description).GetPolygonGroupMaterialSlotNames();
    TMap<int32, FPolygonGroupID> TargetGroups;
    for (const auto& Group : View.Groups)
        if (View.Slots.IsValidIndex(Group.Value))
        {
            Names[Group.Key] = View.Slots[Group.Value].Imported;
            TargetGroups.Add(Group.Value, Group.Key);
        }
    TMap<FPolygonID, int32> Moves;
    for (const auto& Face : View.FaceOverrides)
    {
        const FPolygonID Polygon = Description.GetTrianglePolygon(Face.Key);
        if (!View.Slots.IsValidIndex(Face.Value) || Moves.FindOrAdd(Polygon, Face.Value) != Face.Value)
        {
            Why = TEXT("骨骼网格分段的材质覆盖无法唯一映射到源多边形。");
            return false;
        }
    }
    for (const auto& Move : Moves)
    {
        auto* Target = TargetGroups.Find(Move.Value);
        if (!Target)
        {
            auto Group = Description.CreatePolygonGroup();
            Names[Group] = View.Slots[Move.Value].Imported;
            Target = &TargetGroups.Add(Move.Value, Group);
        }
        if (Description.GetPolygonPolygonGroup(Move.Key) != *Target)
            Description.SetPolygonPolygonGroup(Move.Key, *Target);
    }
    return true;
}

FWyReadSlotScope::FWyReadSlotScope(const FWyMeshSlotView& InView, const FWyLocalSlots* Source) : View(InView), Managed(Source != nullptr)
{
    if (Source)
    {
        TArray<int32> Keys;
        Source->GetKeys(Keys);
        Keys.Sort();
        for (int32 Local : Keys)
        {
            FName Imported = Source->FindChecked(Local);
            int32 Index = View.Slots.IndexOfByPredicate([&](const auto& S) { return S.Imported == Imported; });
            if (Index == INDEX_NONE)
                continue;
            LocalToGlobal.Add(Local, Index);
            if (!GlobalToLocal.Contains(Index))
                GlobalToLocal.Add(Index, Local);
        }
    }
}

int32 FWyReadSlotScope::ReadFace(FTriangleID Triangle, FPolygonGroupID Group, int32 Original)
{
    const int32* Global = View.FaceOverrides.Find(Triangle);
    if (Global && *Global == INDEX_NONE) return INDEX_NONE;
    if (!Global) Global = View.Groups.Find(Group);
    if (!Global || !View.Slots.IsValidIndex(*Global))
        return Original >= 0 ? Original : 0;
    if (const auto* Old = LocalToGlobal.Find(Original); Old && *Old == *Global)
    {
        UsedIds.Add(Original);
        return Original;
    }
    if (const auto* Existing = GlobalToLocal.Find(*Global))
    {
        UsedIds.Add(*Existing);
        return *Existing;
    }
    int32 Local = *Global;
    if (LocalToGlobal.Contains(Local))
    {
        while (LocalToGlobal.Contains(NextFree)) ++NextFree;
        Local = NextFree++;
    }
    LocalToGlobal.Add(Local, *Global);
    GlobalToLocal.Add(*Global, Local);
    UsedIds.Add(Local);
    if (Managed) EditorSlots.Add(Local);
    return Local;
}

FString WyMaxMaterialSlotName(FName Display, const FString& AssetPackage, const FString& VehicleBase, const FString& VehicleName)
{
    const FString Label = Display.ToString();
    const FString Prefix = TEXT("MI_") + VehicleName + TEXT("_");
    // Artists may give a slot its bound asset's full UE name. Collapse that
    // case only: a short Max purpose can itself start with the vehicle name.
    if (Label.Len() > Prefix.Len() && Label.StartsWith(Prefix, ESearchCase::CaseSensitive) &&
        AssetPackage.Equals(VehicleBase / TEXT("MaterialInstance") / Label, ESearchCase::IgnoreCase))
        return TEXT("MI_") + Label.Mid(Prefix.Len());
    return Label;
}

TArray<TSharedPtr<FJsonValue>> FWyReadSlotScope::ToJson(const FString& VehicleBase, const FString& VehicleName) const
{
    TArray<TSharedPtr<FJsonValue>> Result;
    TArray<int32> Keys = UsedIds.Array();
    Keys.Sort();
    for (int32 Local : Keys)
    {
        const auto& Slot = View.Slots[LocalToGlobal.FindChecked(Local)];
        FString Name = WyMaxMaterialSlotName(Slot.Display, Slot.Asset, VehicleBase, VehicleName);
        const bool Unassigned = Managed && !EditorSlots.Contains(Local) && Slot.Display == WyUnassignedMaterialSlot;
        if ((!Managed && Slot.LegacyPlaceholder) || (Unassigned && Slot.Asset.IsEmpty()))
            continue;
        if (Slot.Display.IsNone())
            Name = FString::Printf(TEXT("Material_%d"), Local);
        auto Row = MakeShared<FJsonObject>();
        Row->SetNumberField(TEXT("id"), Local);
        Row->SetStringField(TEXT("name"), Name);
        Row->SetStringField(TEXT("asset"), Slot.Asset);
        Result.Add(MakeShared<FJsonValueObject>(Row));
    }
    return Result;
}
