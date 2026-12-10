#include "BridgeAssets.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "BlueprintEditorSettings.h"
#include "BridgeAnimBlueprint.h"
#include "BridgeMaterials.h"
#include "BridgeMeshSlots.h"
#include "BridgeVehicleBlueprint.h"
#include "BridgeWheelBindings.h"
#include "Chaos/Convex.h"
#include "CompGeom/ConvexHull3.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Engine/Blueprint.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshLODSettings.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "MeshElementRemappings.h"
#include "Misc/App.h"
#include "Misc/Change.h"
#include "Misc/PackageName.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/SecureHash.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "ReferenceSkeleton.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "ScopedTransaction.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/JsonSerializer.h"
#include "SkeletalMeshAttributes.h"
#include "SkeletalMeshCompiler.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"

#include <cmath>

#define LOCTEXT_NAMESPACE "WyVehicleBridgeAssets"

namespace WyAssets
{
using JArray = TArray<TSharedPtr<FJsonValue>>;
using JObject = TSharedPtr<FJsonObject>;
static const FName OwnerAttribute(TEXT("WyVehiclePartOwner"));
static const FName PartNameAttribute(TEXT("WyVehiclePartName"));
static const FName UVCountAttribute(TEXT("WyVehicleOriginalUVCount"));

// Advance once per batch so a single dense mesh can repaint the progress window.
void EnterGeometryBatch(FScopedSlowTask &Progress, int32 Index, int32 Count)
{
    constexpr int32 BatchSize = 4096;
    if (Index % BatchSize == 0)
        Progress.EnterProgressFrame(FMath::Min(BatchSize, Count - Index));
}

JObject Error(const FString &Message)
{
    auto O = MakeShared<FJsonObject>();
    O->SetBoolField(TEXT("ok"), false);
    O->SetStringField(TEXT("error"), Message);
    return O;
}
TSharedPtr<FJsonValue> JV(const JObject &O)
{
    return MakeShared<FJsonValueObject>(O);
}
TSharedPtr<FJsonValue> JA(const JArray &A)
{
    return MakeShared<FJsonValueArray>(A);
}
TSharedPtr<FJsonValue> JN(double V)
{
    return MakeShared<FJsonValueNumber>(V);
}
JArray Vec(const FVector &V)
{
    return {JN(V.X), JN(V.Y), JN(V.Z)};
}
JArray Vec4(const FVector4f &V)
{
    return {JN(V.X), JN(V.Y), JN(V.Z), JN(V.W)};
}
bool Numbers(const TSharedPtr<FJsonValue> &V, int32 Count, TArray<double> &Out, bool StrictNumeric = false)
{
    const JArray *A = nullptr;
    if (!V || !V->TryGetArray(A) || A->Num() != Count)
        return false;
    Out.Reset();
    for (const auto &X : *A)
    {
        double N;
        if (!X || (StrictNumeric && X->Type != EJson::Number) || !X->TryGetNumber(N) || !FMath::IsFinite(N) || FMath::Abs(N) > 1.e8)
            return false;
        Out.Add(N);
    }
    return true;
}
bool VectorField(const JObject &O, const TCHAR *Name, int32 Count, TArray<double> &Out)
{
    const auto *Value = O->Values.Find(Name);
    return Value && Numbers(*Value, Count, Out);
}
bool IntegerField(const JObject &O, const TCHAR *Name, int32 &Out, int32 Min = 0, int32 Max = 64)
{
    double D;
    if (!O->TryGetNumberField(Name, D) || !FMath::IsFinite(D) || D < Min || D > Max || FMath::FloorToDouble(D) != D)
        return false;
    Out = int32(D);
    return true;
}
bool SafeSegment(const FString &S)
{
    return !S.IsEmpty() && !S.Contains(TEXT("/")) && !S.Contains(TEXT("\\")) && !S.Contains(TEXT(".")) &&
           FPackageName::IsValidLongPackageName(TEXT("/Game/") + S);
}
struct FVehicle
{
    FString Type, Name, Variant, Base, SkeletonPath;
    FString AssetSuffix() const
    {
        return Variant.Equals(TEXT("Base"), ESearchCase::CaseSensitive) ? Name : Name + TEXT("_") + Variant;
    }
    FString Blueprint(bool Animation) const
    {
        return Base / (Animation ? TEXT("AnimBlueprint") : TEXT("Blueprint")) /
               ((Animation ? TEXT("ABP_") : TEXT("BP_")) + AssetSuffix());
    }
    FString Skeletal() const
    {
        return Base / TEXT("SkeletalMesh") / (TEXT("SK_") + Name);
    }
    FString StaticMesh(const FString &Part) const
    {
        return Base / TEXT("StaticMesh") / (TEXT("SM_") + Part);
    }
    FString Physics() const
    {
        return Base / TEXT("PhysicsAsset") / (TEXT("PHYS_") + Name + TEXT("_Body"));
    }
};
bool Vehicle(const JObject &R, FVehicle &V)
{
    const JObject *O = nullptr;
    if (!R->TryGetObjectField(TEXT("vehicle"), O) || !(*O)->TryGetStringField(TEXT("type"), V.Type) ||
        !(*O)->TryGetStringField(TEXT("name"), V.Name) || !(*O)->TryGetStringField(TEXT("variant"), V.Variant))
        return false;
    if (!SafeSegment(V.Type) || !SafeSegment(V.Name) || !SafeSegment(V.Variant))
        return false;
    V.Base = TEXT("/Game/Vehicle") / V.Type / V.Name / (V.Name + TEXT("_") + V.Variant);
    return FPackageName::IsValidLongPackageName(V.Base);
}
UObject *FindAsset(const FString &Package)
{
    FSoftObjectPath AssetPath(Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Package));
    AssetPath.FixupCoreRedirects();
    const FString ObjectPath = AssetPath.ToString();
    if (auto *Existing = FindObject<UObject>(nullptr, *ObjectPath))
        return Existing;
    // Loading a nonexistent package leaves an empty UPackage in the editor, even during preflight.
    if (!FPackageName::DoesPackageExist(AssetPath.GetLongPackageName()))
        return nullptr;
    return LoadObject<UObject>(nullptr, *ObjectPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
}
FString ResolveSkeletonPath(const FVehicle &V)
{
    const FString Canonical = V.Base / TEXT("Skeleton") / (TEXT("SKEL_") + V.AssetSuffix());
    if (!V.Variant.Equals(TEXT("Base"), ESearchCase::CaseSensitive))
        return Canonical;
    const FString Legacy = Canonical + TEXT("_Base");
    if (auto *OldSkeleton = Cast<USkeleton>(FindAsset(Legacy)))
    {
        if (!FindAsset(Canonical))
            return Legacy;
        // Vehicles created with the old name may still have an explicitly bound skeleton.
        auto *Mesh = Cast<USkeletalMesh>(FindAsset(V.Skeletal()));
        if (Mesh && Mesh->GetSkeleton() == OldSkeleton)
            return Legacy;
    }
    return Canonical;
}
JObject Item(const FString &Kind, const FString &Name, int32 Lod, const JObject &Data)
{
    auto O = MakeShared<FJsonObject>();
    O->SetStringField(TEXT("id"), Name);
    O->SetStringField(TEXT("name"), Name);
    O->SetStringField(TEXT("kind"), Kind);
    O->SetNumberField(TEXT("lod"), Lod);
    O->SetObjectField(TEXT("data"), Data);
    return O;
}
JObject Unmatched(const FString &Kind, const FString &Name, int32 Lod, const FString &Why)
{
    auto O = Item(Kind, Name, Lod, MakeShared<FJsonObject>());
    O->SetBoolField(TEXT("unmatched"), true);
    O->SetStringField(TEXT("reason"), Why);
    return O;
}
JObject ReadBones(const FReferenceSkeleton &Ref)
{
    JArray Bones;
    for (int32 I = 0; I < Ref.GetRawBoneNum(); ++I)
    {
        auto B = MakeShared<FJsonObject>();
        const auto &Info = Ref.GetRawRefBoneInfo()[I];
        const FTransform &T = Ref.GetRawRefBonePose()[I];
        B->SetStringField(TEXT("name"), Info.Name.ToString());
        B->SetStringField(TEXT("parent"),
                          Info.ParentIndex < 0 ? TEXT("") : Ref.GetBoneName(Info.ParentIndex).ToString());
        B->SetArrayField(TEXT("translation"), Vec(T.GetTranslation()));
        const FQuat Q = T.GetRotation();
        B->SetArrayField(TEXT("rotation"), {JN(Q.X), JN(Q.Y), JN(Q.Z), JN(Q.W)});
        B->SetArrayField(TEXT("scale"), Vec(T.GetScale3D()));
        Bones.Add(JV(B));
    }
    auto D = MakeShared<FJsonObject>();
    D->SetArrayField(TEXT("bones"), Bones);
    return D;
}
bool ParseBones(const JObject &Data, FReferenceSkeleton &Ref, FString &Why)
{
    const JArray *Bones = nullptr;
    if (!Data->TryGetArrayField(TEXT("bones"), Bones) || Bones->IsEmpty() || Bones->Num() > 65535)
    {
        Why = TEXT("Invalid skeleton bones");
        return false;
    }
    Ref.Empty();
    FReferenceSkeletonModifier Modifier(Ref, nullptr);
    TMap<FString, int32> Names;
    for (const auto &Value : *Bones)
    {
        const JObject *B = nullptr;
        FString Name, Parent;
        TArray<double> T, Q, S;
        if (!Value->TryGetObject(B) || !(*B)->TryGetStringField(TEXT("name"), Name) ||
            !(*B)->TryGetStringField(TEXT("parent"), Parent) || Name.IsEmpty() || Names.Contains(Name) ||
            !VectorField(*B, TEXT("translation"), 3, T) || !VectorField(*B, TEXT("rotation"), 4, Q) ||
            !VectorField(*B, TEXT("scale"), 3, S))
        {
            Why = TEXT("Invalid bone or transform");
            return false;
        }
        const int32 *P = Names.Find(Parent);
        if ((Parent.IsEmpty() && !Names.IsEmpty()) || (!Parent.IsEmpty() && !P))
        {
            Why = TEXT("Bones require one root and parent-before-child order");
            return false;
        }
        FQuat Rot(Q[0], Q[1], Q[2], Q[3]);
        if (Rot.SizeSquared() < 1.e-12 || FMath::Abs(S[0]) < 1.e-8 || FMath::Abs(S[1]) < 1.e-8 ||
            FMath::Abs(S[2]) < 1.e-8)
        {
            Why = TEXT("Singular bone transform");
            return false;
        }
        Rot.Normalize();
        Modifier.Add(FMeshBoneInfo(FName(*Name), Name, P ? *P : INDEX_NONE),
                     FTransform(Rot, FVector(T[0], T[1], T[2]), FVector(S[0], S[1], S[2])));
        Names.Add(Name, Names.Num());
    }
    return true;
}
int32 VehicleBodyBone(const FReferenceSkeleton &Ref)
{
    const int32 Root = Ref.FindBoneIndex(TEXT("Root"));
    const int32 Body = Ref.FindBoneIndex(TEXT("Body"));
    return Root == 0 && Body != INDEX_NONE && Ref.GetParentIndex(Body) == Root ? Body : INDEX_NONE;
}
FTransform BoneTransform(const FReferenceSkeleton &Ref, int32 Bone)
{
    FTransform T = Ref.GetRefBonePose()[Bone];
    for (int32 P = Ref.GetParentIndex(Bone); P != INDEX_NONE; P = Ref.GetParentIndex(P))
        T = T * Ref.GetRefBonePose()[P];
    return T;
}

struct FMeshInput
{
    TArray<FVector3f> Positions, Normals;
    TArray<FVector4f> Colors, Tangents;
    TArray<FIntVector> Triangles;
    TArray<TArray<FVector2f>> UVs;
    TArray<TArray<UE::AnimationCore::FBoneWeight>> Weights;
    TArray<int32> MaterialIds, LocalFaceIds;
    TMap<int32, FString> SlotNames;
    bool HasNamedSlots = false;
};
bool ParseMesh(const JObject &D, const FReferenceSkeleton *Ref, FMeshInput &M, FString &Why)
{
    const JArray *P = nullptr, *T = nullptr, *N = nullptr, *C = nullptr, *Tang = nullptr, *UV = nullptr, *W = nullptr;
    if (!D->TryGetArrayField(TEXT("positions"), P) || !D->TryGetArrayField(TEXT("triangles"), T) ||
        !D->TryGetArrayField(TEXT("normals"), N) || !D->TryGetArrayField(TEXT("colors"), C) ||
        !D->TryGetArrayField(TEXT("tangents"), Tang) || !D->TryGetArrayField(TEXT("uvs"), UV) || P->IsEmpty() ||
        T->IsEmpty() || P->Num() > 2000000 || T->Num() > 2000000 || UV->Num() < 1 || UV->Num() > 8)
    {
        Why = TEXT("Incomplete or excessive mesh payload");
        return false;
    }
    const int32 Corners = T->Num() * 3;
    if (N->Num() != Corners || C->Num() != Corners || Tang->Num() != Corners)
    {
        Why = TEXT("Mesh corner channel lengths disagree");
        return false;
    }
    TArray<double> V;
    for (const auto &Value : *P)
    {
        if (!Numbers(Value, 3, V))
        {
            Why = TEXT("Invalid position");
            return false;
        }
        M.Positions.Emplace(V[0], V[1], V[2]);
    }
    for (const auto &Value : *T)
    {
        if (!Numbers(Value, 3, V))
        {
            Why = TEXT("Invalid triangle");
            return false;
        }
        FIntVector Face;
        for (int32 K = 0; K < 3; ++K)
        {
            if (V[K] < 0 || V[K] >= M.Positions.Num() || FMath::FloorToDouble(V[K]) != V[K])
            {
                Why = TEXT("Triangle index out of range");
                return false;
            }
            Face[K] = int32(V[K]);
        }
        if (Face.X == Face.Y || Face.Y == Face.Z || Face.Z == Face.X)
        {
            Why = TEXT("Repeated triangle vertex");
            return false;
        }
        M.Triangles.Add(Face);
    }
    for (int32 I = 0; I < Corners; ++I)
    {
        if (!Numbers((*N)[I], 3, V))
        {
            Why = TEXT("Invalid normal");
            return false;
        }
        M.Normals.Emplace(V[0], V[1], V[2]);
        if (!Numbers((*C)[I], 4, V))
        {
            Why = TEXT("Invalid color");
            return false;
        }
        M.Colors.Emplace(V[0], V[1], V[2], V[3]);
        if (!Numbers((*Tang)[I], 4, V) || FMath::Abs(FMath::Abs(V[3]) - 1) > 1.e-5)
        {
            Why = TEXT("Invalid tangent/sign");
            return false;
        }
        M.Tangents.Emplace(V[0], V[1], V[2], V[3]);
    }
    for (const auto &Channel : *UV)
    {
        const JArray *Values = nullptr;
        if (!Channel->TryGetArray(Values) || Values->Num() != Corners)
        {
            Why = TEXT("Invalid UV channel");
            return false;
        }
        auto &Out = M.UVs.AddDefaulted_GetRef();
        for (const auto &U : *Values)
        {
            if (!Numbers(U, 2, V))
            {
                Why = TEXT("Invalid UV");
                return false;
            }
            Out.Emplace(V[0], V[1]);
        }
    }
    M.HasNamedSlots = D->HasField(TEXT("materialSlots"));
    if (M.HasNamedSlots)
    {
        const JArray *Rows = nullptr;
        if (!D->TryGetArrayField(TEXT("materialSlots"), Rows) || Rows->Num() > 65536 || !D->HasTypedField<EJson::Array>(TEXT("materialIds")))
        {
            Why = TEXT("Expected materialSlots and per-triangle materialIds arrays");
            return false;
        }
        for (const auto& Row : *Rows)
        {
            const JObject* Obj = nullptr;
            FString Name;
            int32 Id;
            if (!Row->TryGetObject(Obj) || !IntegerField(*Obj, TEXT("id"), Id, 0, 65535) ||
                !(*Obj)->TryGetStringField(TEXT("name"), Name) || M.SlotNames.Contains(Id))
            {
                Why = TEXT("Invalid or duplicate local material slot");
                return false;
            }
            M.SlotNames.Add(Id, MoveTemp(Name));
        }
    }
    const JArray *Materials = nullptr;
    if (D->TryGetArrayField(TEXT("materialIds"), Materials))
    {
        if (Materials->Num() != T->Num())
        {
            Why = TEXT("materialIds must match triangle count");
            return false;
        }
        for (const auto &X : *Materials)
        {
            double Id;
            if (!X->TryGetNumber(Id) || !FMath::IsFinite(Id) || Id < 0 || Id > (M.HasNamedSlots ? 65535 : 4095) || FMath::FloorToDouble(Id) != Id)
            {
                Why = TEXT("Invalid material slot index");
                return false;
            }
            M.MaterialIds.Add(int32(Id));
        }
    }
    if (Ref)
    {
        if (!D->TryGetArrayField(TEXT("weights"), W) || W->Num() != M.Positions.Num())
        {
            Why = TEXT("Skin weights required for every source vertex");
            return false;
        }
        for (const auto &Value : *W)
        {
            const JArray *Influences = nullptr;
            if (!Value->TryGetArray(Influences) || Influences->IsEmpty() || Influences->Num() > 12)
            {
                Why = TEXT("Invalid skin influences");
                return false;
            }
            auto &Weights = M.Weights.AddDefaulted_GetRef();
            double Sum = 0;
            TSet<int32> Seen;
            for (const auto &Influence : *Influences)
            {
                const JObject *O = nullptr;
                FString Bone;
                double Weight;
                if (!Influence->TryGetObject(O) || !(*O)->TryGetStringField(TEXT("bone"), Bone) ||
                    !(*O)->TryGetNumberField(TEXT("weight"), Weight) || !FMath::IsFinite(Weight) || Weight <= 0 ||
                    Weight > 1)
                {
                    Why = TEXT("Invalid skin weight");
                    return false;
                }
                int32 Index = Ref->FindBoneIndex(FName(*Bone));
                if (Index < 0 || Seen.Contains(Index))
                {
                    Why = TEXT("Unknown or duplicate skin bone: ") + Bone;
                    return false;
                }
                Seen.Add(Index);
                Sum += Weight;
                Weights.Emplace(Index, float(Weight));
            }
            if (FMath::Abs(Sum - 1) > 1.e-3)
            {
                Why = TEXT("Skin weights must sum to one");
                return false;
            }
        }
    }
    return true;
}

class FPartOwnership
{
    enum class EPhase
    {
        SourceParts,
        Vertices,
        Triangles,
        Components,
        Assign,
        Done
    };
    EPhase Phase = EPhase::SourceParts;
    int32 Cursor = 0, SourceRangeOffset = 0;
    bool bValidLegacyNames = true;
    TArray<FName> LegacyNames, Known;
    TSet<FName> Unique;
    TMap<FVertexID, FName> RangeNames;
    TArray<int32> Parents;
    TMap<int32, FName> Components;
    TMap<FName, int32> PartIndices;

    int32 Root(int32 I)
    {
        while (Parents[I] != I)
        {
            Parents[I] = Parents[Parents[I]];
            I = Parents[I];
        }
        return I;
    }
    void Next(EPhase NewPhase)
    {
        Phase = NewPhase;
        Cursor = 0;
    }

  public:
    TMap<FVertexID, int32> Owners;
    TArray<FString> Names;
    FString Why;

    // No UE element iterators or attribute views survive the current slice.
    bool Step(const FMeshDescription& M)
    {
        const FSkeletalMeshConstAttributes A(M);
        const auto Stable = M.VertexAttributes().GetAttributesRef<FName>(PartNameAttribute);
        const auto Legacy = M.VertexAttributes().GetAttributesRef<int32>(OwnerAttribute);
        const bool bUseRanges = !Stable.IsValid() && !Legacy.IsValid();
        int32 Budget = 512;
        while (Budget-- > 0 && Why.IsEmpty())
        {
            switch (Phase)
            {
            case EPhase::SourceParts: {
                if (!A.HasSourceGeometryParts() || Cursor >= A.SourceGeometryParts().GetArraySize())
                {
                    bValidLegacyNames &= A.HasSourceGeometryParts();
                    Parents.Init(INDEX_NONE, M.Vertices().GetArraySize());
                    Known.SetNum(M.Vertices().GetArraySize());
                    Next(EPhase::Vertices);
                    break;
                }
                const FSourceGeometryPartID Part(Cursor);
                if (!A.SourceGeometryParts().IsValid(Part))
                {
                    ++Cursor;
                    break;
                }
                const FName Name = A.GetSourceGeometryPartNames()[Part];
                if (SourceRangeOffset == 0)
                {
                    bValidLegacyNames &= !Name.IsNone() && !Unique.Contains(Name);
                    Unique.Add(Name);
                    LegacyNames.Add(Name);
                }
                if (bUseRanges)
                {
                    const auto Range = A.GetSourceGeometryPartVertexOffsetAndCounts()[Part];
                    if (Range.Num() != 2 || Range[0] < 0 || Range[1] < 0 || int64(Range[0]) + Range[1] > MAX_int32)
                    {
                        Why = TEXT("Invalid legacy source part range");
                        break;
                    }
                    while (SourceRangeOffset < Range[1] && Budget >= 0)
                    {
                        const FVertexID V(Range[0] + SourceRangeOffset++);
                        if (!M.IsVertexValid(V) || RangeNames.Contains(V))
                        {
                            Why = TEXT("Stale or overlapping legacy source part range");
                            break;
                        }
                        RangeNames.Add(V, Name);
                        --Budget;
                    }
                    if (SourceRangeOffset < Range[1])
                        break;
                }
                SourceRangeOffset = 0;
                ++Cursor;
                break;
            }
            case EPhase::Vertices: {
                if (Cursor >= Known.Num())
                {
                    Next(EPhase::Triangles);
                    break;
                }
                const FVertexID V(Cursor++);
                if (!M.IsVertexValid(V))
                    break;
                Parents[V.GetValue()] = V.GetValue();
                FName Name = Stable.IsValid() ? Stable[V] : NAME_None;
                if (Name.IsNone() && Legacy.IsValid() && Legacy[V] != INDEX_NONE)
                {
                    if (!bValidLegacyNames || !LegacyNames.IsValidIndex(Legacy[V]))
                    {
                        Why = TEXT("Legacy vertex part identity is invalid");
                        break;
                    }
                    Name = LegacyNames[Legacy[V]];
                }
                if (bUseRanges)
                {
                    if (!bValidLegacyNames)
                    {
                        Why = TEXT("Source part identity metadata is missing or ambiguous");
                        break;
                    }
                    Name = RangeNames.FindRef(V);
                }
                Known[V.GetValue()] = Name;
                break;
            }
            case EPhase::Triangles: {
                if (Cursor >= M.Triangles().GetArraySize())
                {
                    Next(EPhase::Components);
                    break;
                }
                const FTriangleID T(Cursor++);
                if (!M.IsTriangleValid(T))
                    break;
                const auto Vs = M.GetTriangleVertices(T);
                if (!Parents.IsValidIndex(Vs[0].GetValue()) || !Parents.IsValidIndex(Vs[1].GetValue()) ||
                    !Parents.IsValidIndex(Vs[2].GetValue()) || Parents[Vs[0].GetValue()] == INDEX_NONE ||
                    Parents[Vs[1].GetValue()] == INDEX_NONE || Parents[Vs[2].GetValue()] == INDEX_NONE)
                {
                    Why = TEXT("Topology changed while resolving source part ownership");
                    break;
                }
                const int32 First = Root(Vs[0].GetValue());
                for (int32 K = 1; K < 3; ++K)
                    Parents[Root(Vs[K].GetValue())] = First;
                break;
            }
            case EPhase::Components: {
                if (Cursor >= Known.Num())
                {
                    TSet<FName> Used;
                    for (const auto& Pair : Components)
                        Used.Add(Pair.Value);
                    for (FName Name : LegacyNames)
                        if (Used.Contains(Name) && !PartIndices.Contains(Name))
                            PartIndices.Add(Name, Names.Add(Name.ToString()));
                    Next(EPhase::Assign);
                    break;
                }
                const int32 I = Cursor++;
                if (Known[I].IsNone())
                    break;
                FName& Name = Components.FindOrAdd(Root(I), Known[I]);
                if (Name != Known[I])
                    Why = TEXT("Connected geometry contains more than one part identity");
                break;
            }
            case EPhase::Assign: {
                if (Cursor >= Known.Num())
                {
                    Next(EPhase::Done);
                    break;
                }
                const FVertexID V(Cursor++);
                if (!M.IsVertexValid(V))
                    break;
                if (Parents[V.GetValue()] == INDEX_NONE)
                {
                    Why = TEXT("Topology changed while resolving source part ownership");
                    break;
                }
                const auto* Name = Components.Find(Root(V.GetValue()));
                if (!Name)
                {
                    Why = TEXT("Connected geometry has no uniquely known part identity");
                    break;
                }
                int32& Part = PartIndices.FindOrAdd(*Name, INDEX_NONE);
                if (Part == INDEX_NONE)
                    Part = Names.Add(Name->ToString());
                Owners.Add(V, Part);
                break;
            }
            case EPhase::Done:
                return true;
            }
        }
        return !Why.IsEmpty() || Phase == EPhase::Done;
    }
};

bool PartOwners(const FMeshDescription& M, TMap<FVertexID, int32>& Owner, TArray<FString>& Names, FString& Why)
{
    FPartOwnership Parts;
    while (!Parts.Step(M))
    {
    }
    Owner = MoveTemp(Parts.Owners);
    Names = MoveTemp(Parts.Names);
    Why = MoveTemp(Parts.Why);
    return Why.IsEmpty();
}

struct FPartPayload
{
    FString Name, Kind, Why;
    int32 Lod = 0;
    FWyReadSlotScope Materials;
    TMap<FVertexID, int32> Indices;
    JArray Positions, Triangles, Normals, Colors, Tangents, MaterialIds, Weights;
    TArray<JArray> UVs;
    bool KnownUVCount;
    int32 UVCount = 1;

    FPartPayload(FString InName, bool Skeletal, int32 InLod, const FMeshDescription& M, const FWyMeshSlotView& View,
                 const FWyLocalSlots* Slots)
        : Name(MoveTemp(InName)), Kind(Skeletal ? TEXT("skeletalPart") : TEXT("staticMesh")), Lod(InLod),
          Materials(View, Slots), KnownUVCount(M.VertexAttributes().HasAttribute(UVCountAttribute))
    {
        UVs.SetNum(FStaticMeshConstAttributes(M).GetVertexInstanceUVs().GetNumChannels());
    }
    void Vertex(FVertexID V, const FStaticMeshConstAttributes& A, const FMeshDescription& M,
                const FReferenceSkeleton* Ref)
    {
        Indices.Add(V, Positions.Num());
        Positions.Add(JA(Vec(FVector(A.GetVertexPositions()[V]))));
        if (KnownUVCount)
        {
            const auto Counts = M.VertexAttributes().GetAttributesRef<int32>(UVCountAttribute);
            const int32 Count = Counts.IsValid() ? Counts[V] : 0;
            if (Count < 1 || Count > UVs.Num())
                KnownUVCount = false;
            else
                UVCount = FMath::Max(UVCount, Count);
        }
        if (Ref)
        {
            JArray Influences;
            const FSkeletalMeshConstAttributes Skin(M);
            for (auto W : Skin.GetVertexSkinWeights().Get(V))
            {
                auto O = MakeShared<FJsonObject>();
                const int32 B = W.GetBoneIndex();
                O->SetStringField(TEXT("bone"),
                                  B >= 0 && B < Ref->GetNum() ? Ref->GetBoneName(B).ToString() : TEXT(""));
                O->SetNumberField(TEXT("weight"), W.GetWeight());
                Influences.Add(JV(O));
            }
            Weights.Add(MakeShared<FJsonValueArray>(MoveTemp(Influences)));
        }
    }
    void Face(FTriangleID T, const FStaticMeshConstAttributes& A, const FMeshDescription& M)
    {
        if (!Why.IsEmpty())
            return;
        const auto V = M.GetTriangleVertices(T);
        const auto Local = M.TriangleAttributes().GetAttributesRef<int32>(WyLocalFaceMaterialID);
        const int32 Id = Materials.ReadFace(T, M.GetTrianglePolygonGroup(T), Local.IsValid() ? Local[T] : INDEX_NONE);
        if (Id == INDEX_NONE)
        {
            Why = TEXT("网格分段的材质覆盖无法唯一映射到源三角形。");
            return;
        }
        Triangles.Add(
            JA({JN(Indices.FindChecked(V[0])), JN(Indices.FindChecked(V[1])), JN(Indices.FindChecked(V[2]))}));
        MaterialIds.Add(JN(Id));
        for (const auto VI : M.GetTriangleVertexInstances(T))
        {
            Normals.Add(JA(Vec(FVector(A.GetVertexInstanceNormals()[VI]))));
            Colors.Add(JA(Vec4(A.GetVertexInstanceColors()[VI])));
            const FVector3f Tan = A.GetVertexInstanceTangents()[VI];
            Tangents.Add(JA({JN(Tan.X), JN(Tan.Y), JN(Tan.Z), JN(A.GetVertexInstanceBinormalSigns()[VI])}));
            for (int32 Ch = 0; Ch < UVs.Num(); ++Ch)
            {
                const auto U = A.GetVertexInstanceUVs().Get(VI, Ch);
                if (U != FVector2f::ZeroVector)
                    UVCount = FMath::Max(UVCount, Ch + 1);
                UVs[Ch].Add(JA({JN(U.X), JN(U.Y)}));
            }
        }
    }
    JObject Finish(const FVehicle& Vehicle)
    {
        if (!Why.IsEmpty())
            return Unmatched(Kind, Name, Lod, Why);
        const bool Skeletal = Kind == TEXT("skeletalPart");
        auto Data = MakeShared<FJsonObject>();
        if (KnownUVCount)
            UVs.SetNum(FMath::Min(UVs.Num(), UVCount));
        JArray Channels;
        for (auto& UV : UVs)
            Channels.Add(MakeShared<FJsonValueArray>(MoveTemp(UV)));
        Data->SetArrayField(TEXT("positions"), MoveTemp(Positions));
        Data->SetArrayField(TEXT("triangles"), MoveTemp(Triangles));
        Data->SetArrayField(TEXT("uvs"), MoveTemp(Channels));
        Data->SetArrayField(TEXT("normals"), MoveTemp(Normals));
        Data->SetArrayField(TEXT("colors"), MoveTemp(Colors));
        Data->SetArrayField(TEXT("tangents"), MoveTemp(Tangents));
        Data->SetArrayField(TEXT("materialIds"), MoveTemp(MaterialIds));
        Data->SetArrayField(TEXT("materialSlots"), Materials.ToJson(Vehicle.Base, Vehicle.Name));
        if (Skeletal)
            Data->SetArrayField(TEXT("weights"), MoveTemp(Weights));
        return Item(Kind, Name, Lod, Data);
    }
};

void RepairUVIndices(FMeshDescription &M)
{
    FStaticMeshAttributes A(M);
    auto UV = A.GetVertexInstanceUVs();
    M.SetNumUVChannels(UV.GetNumChannels());
    for (auto T : M.Triangles().GetElementIDs())
        for (int32 Ch = 0; Ch < UV.GetNumChannels(); ++Ch)
        {
            auto Existing = M.GetTriangleUVIndices(T, Ch);
            auto VI = M.GetTriangleVertexInstances(T);
            TArray<FUVID> Ids;
            for (int32 C = 0; C < 3; ++C)
            {
                FUVID I = Existing[C];
                if (!M.IsUVValid(I, Ch))
                {
                    I = M.CreateUV(Ch);
                    M.UVAttributes(Ch).GetAttributesRef<FVector2f>(MeshAttribute::UV::UVCoordinate)[I] =
                        UV.Get(VI[C], Ch);
                }
                Ids.Add(I);
            }
            M.SetTriangleUVIndices(T, Ids, Ch);
        }
    M.RebuildIndexers();
}
template <typename Container> void Identity(TSparseArray<int32> &Map, const Container &C)
{
    for (auto I : C.GetElementIDs())
        Map.Insert(I.GetValue(), I.GetValue());
}
bool ReplaceMesh(FMeshDescription &M, const FMeshInput &Input, const FString &Part, bool Skeletal,
                 const TArray<FName> &MaterialNames, FString &Why)
{
    M.VertexAttributes().RegisterAttribute<int32>(UVCountAttribute, 1, -1, EMeshAttributeFlags::None);
    TArray<FString> Names;
    TMap<FVertexID, int32> Owners;
    int32 Target = 0;
    if (Skeletal)
    {
        FSkeletalMeshAttributes SA(M);
        SA.Register();
        if (M.Vertices().Num() > 0 && !PartOwners(M, Owners, Names, Why))
            return false;
        Target = Names.IndexOfByKey(Part);
        if (Target == INDEX_NONE)
            Target = Names.Add(Part);
        auto OA = M.VertexAttributes().RegisterAttribute<int32>(OwnerAttribute, 1, -1, EMeshAttributeFlags::None);
        auto Stable =
            M.VertexAttributes().RegisterAttribute<FName>(PartNameAttribute, 1, NAME_None, EMeshAttributeFlags::None);
        for (auto V : M.Vertices().GetElementIDs())
        {
            OA[V] = Owners[V];
            Stable[V] = FName(*Names[Owners[V]]);
        }
    }
    FStaticMeshAttributes A(M);
    A.Register();
    RepairUVIndices(M);
    TArray<FTriangleID> Remove;
    TArray<FPolygonGroupID> Groups;
    for (auto T : M.Triangles().GetElementIDs())
        if (!Skeletal || Owners[M.GetTriangleVertices(T)[0]] == Target)
        {
            Remove.Add(T);
            Groups.Add(M.GetTrianglePolygonGroup(T));
        }
    M.DeleteTriangles(Remove);
    TArray<FVertexID> Orphans;
    for (auto V : M.Vertices().GetElementIDs())
        if ((!Skeletal || Owners.FindRef(V) == Target) && M.GetVertexVertexInstanceIDs(V).IsEmpty() &&
            M.GetVertexConnectedEdgeIDs(V).IsEmpty())
            Orphans.Add(V);
    for (auto V : Orphans)
        M.DeleteVertex(V);
    FPolygonGroupID Group = Groups.IsEmpty() ? FPolygonGroupID(INDEX_NONE) : Groups[0];
    if (Input.MaterialIds.IsEmpty() && !M.IsPolygonGroupValid(Group))
    {
        Group = M.CreatePolygonGroup();
        A.GetPolygonGroupMaterialSlotNames()[Group] = FName(TEXT("DefaultMaterial"));
    }
    auto UV = A.GetVertexInstanceUVs();
    UV.SetNumChannels(FMath::Max(UV.GetNumChannels(), Input.UVs.Num()));
    M.SetNumUVChannels(UV.GetNumChannels());
    TArray<FVertexID> NewVertices;
    auto Pos = A.GetVertexPositions();
    for (int32 I = 0; I < Input.Positions.Num(); ++I)
    {
        auto V = M.CreateVertex();
        M.VertexAttributes().GetAttributesRef<int32>(UVCountAttribute)[V] = Input.UVs.Num();
        Pos[V] = Input.Positions[I];
        NewVertices.Add(V);
        if (Skeletal)
        {
            M.VertexAttributes().GetAttributesRef<int32>(OwnerAttribute)[V] = Target;
            M.VertexAttributes().GetAttributesRef<FName>(PartNameAttribute)[V] = FName(*Part);
            FSkeletalMeshAttributes(M).GetVertexSkinWeights().Set(V, Input.Weights[I]);
        }
    }
    auto OriginalIds = M.TriangleAttributes().RegisterAttribute<int32>(WyLocalFaceMaterialID, 1, INDEX_NONE, EMeshAttributeFlags::None);
    TMap<FName, FPolygonGroupID> GroupsBySlot;
    for (auto G : M.PolygonGroups().GetElementIDs())
        GroupsBySlot.Add(A.GetPolygonGroupMaterialSlotNames()[G], G);
    FScopedSlowTask Faces(Input.Triangles.Num(), LOCTEXT("WriteFaces", "写入三角形与顶点属性"));
    for (int32 I = 0; I < Input.Triangles.Num(); ++I)
    {
        EnterGeometryBatch(Faces, I, Input.Triangles.Num());
        TArray<FVertexInstanceID> Corners;
        for (int32 C = 0; C < 3; ++C)
        {
            int32 K = I * 3 + C;
            auto VI = M.CreateVertexInstance(NewVertices[Input.Triangles[I][C]]);
            A.GetVertexInstanceNormals()[VI] = Input.Normals[K];
            A.GetVertexInstanceColors()[VI] = Input.Colors[K];
            const auto &T = Input.Tangents[K];
            A.GetVertexInstanceTangents()[VI] = FVector3f(T.X, T.Y, T.Z);
            A.GetVertexInstanceBinormalSigns()[VI] = T.W;
            for (int32 Ch = 0; Ch < UV.GetNumChannels(); ++Ch)
                UV.Set(VI, Ch, Input.UVs.IsValidIndex(Ch) ? Input.UVs[Ch][K] : FVector2f::ZeroVector);
            Corners.Add(VI);
        }
        FPolygonGroupID FaceGroup =
            Groups.Num() == Input.Triangles.Num() && M.IsPolygonGroupValid(Groups[I]) ? Groups[I] : Group;
        if (Input.MaterialIds.IsValidIndex(I))
        {
            const FName Name = MaterialNames[Input.MaterialIds[I]];
            if (const auto* Existing = GroupsBySlot.Find(Name))
                FaceGroup = *Existing;
            else
            {
                FaceGroup = M.CreatePolygonGroup();
                A.GetPolygonGroupMaterialSlotNames()[FaceGroup] = Name;
                GroupsBySlot.Add(Name, FaceGroup);
            }
        }
        auto T = M.CreateTriangle(FaceGroup, Corners);
        OriginalIds[T] = Input.LocalFaceIds.IsValidIndex(I) ? Input.LocalFaceIds[I] : INDEX_NONE;
        for (int32 Ch = 0; Ch < UV.GetNumChannels(); ++Ch)
        {
            TArray<FUVID> Ids;
            for (auto VI : Corners)
            {
                auto U = M.CreateUV(Ch);
                M.UVAttributes(Ch).GetAttributesRef<FVector2f>(MeshAttribute::UV::UVCoordinate)[U] = UV.Get(VI, Ch);
                Ids.Add(U);
            }
            M.SetTriangleUVIndices(T, Ids, Ch);
        }
    }
    if (Skeletal)
    {
        auto OA = M.VertexAttributes().GetAttributesRef<int32>(OwnerAttribute);
        TArray<FVertexID> Sorted;
        for (auto V : M.Vertices().GetElementIDs())
            Sorted.Add(V);
        Sorted.Sort([&](auto X, auto Y) { return OA[X] == OA[Y] ? X.GetValue() < Y.GetValue() : OA[X] < OA[Y]; });
        FElementIDRemappings Remap;
        for (int32 I = 0; I < Sorted.Num(); ++I)
            Remap.NewVertexIndexLookup.Insert(Sorted[I].GetValue(), I);
        Identity(Remap.NewVertexInstanceIndexLookup, M.VertexInstances());
        Identity(Remap.NewEdgeIndexLookup, M.Edges());
        Identity(Remap.NewTriangleIndexLookup, M.Triangles());
        Identity(Remap.NewPolygonIndexLookup, M.Polygons());
        Identity(Remap.NewPolygonGroupIndexLookup, M.PolygonGroups());
        M.Remap(Remap);
        FSkeletalMeshAttributes SA(M);
        SA.RegisterSourceGeometryPartsAttributes();
        TArray<FSourceGeometryPartID> Old;
        for (auto P : SA.SourceGeometryParts().GetElementIDs())
            Old.Add(P);
        for (auto P : Old)
            SA.DeleteSourceGeometryPart(P);
        OA = M.VertexAttributes().GetAttributesRef<int32>(OwnerAttribute);
        for (int32 I = 0; I < Names.Num(); ++I)
        {
            int32 Offset = 0, Count = 0;
            for (auto V : M.Vertices().GetElementIDs())
                if (OA[V] == I)
                {
                    if (!Count)
                        Offset = V.GetValue();
                    ++Count;
                }
            auto P = SA.CreateSourceGeometryPart();
            SA.GetSourceGeometryPartNames()[P] = FName(*Names[I]);
            SA.GetSourceGeometryPartVertexOffsetAndCounts().Set(P, {Offset, Count});
        }
    }
    TArray<FPolygonGroupID> EmptyGroups;
    for (auto G : M.PolygonGroups().GetElementIDs())
        if (!M.GetNumPolygonGroupTriangles(G))
            EmptyGroups.Add(G);
    for (auto G : EmptyGroups)
        M.DeletePolygonGroup(G);
    FElementIDRemappings Compact;
    M.Compact(Compact);
    M.RebuildIndexers();
    return true;
}
bool PhysicsReference(UPhysicsAsset *Physics, const FVehicle &V, FReferenceSkeleton &Ref)
{
    if (auto *S = Cast<USkeletalMesh>(FindAsset(V.Skeletal())))
    {
        Ref = S->GetRefSkeleton();
        return true;
    }
    if (auto *S = Cast<USkeleton>(FindAsset(V.SkeletonPath)))
    {
        Ref = S->GetReferenceSkeleton();
        return true;
    }
    if (auto *S = Physics->GetPreviewMesh())
    {
        Ref = S->GetRefSkeleton();
        return true;
    }
    return false;
}

class FVehiclePhysicsLinksChange final : public FCommandChange
{
    TObjectPtr<UPhysicsAsset> Physics;
    TSoftObjectPtr<USkeletalMesh> BeforePreview, AfterPreview;
    bool LinkMesh, LinkPreview, MeshWasDirty, PhysicsWasDirty;

  public:
    FVehiclePhysicsLinksChange(USkeletalMesh *Mesh, UPhysicsAsset *Asset, bool SetMesh, bool SetPreview)
        : Physics(Asset), BeforePreview(Asset->PreviewSkeletalMesh), AfterPreview(Mesh),
          LinkMesh(SetMesh), LinkPreview(SetPreview),
          MeshWasDirty(Mesh->GetPackage()->IsDirty()), PhysicsWasDirty(Asset->GetPackage()->IsDirty()) {}

    void Apply(UObject *O) override
    {
        if (LinkMesh)
        {
            CastChecked<USkeletalMesh>(O)->SetPhysicsAsset(Physics);
            O->MarkPackageDirty();
        }
        if (LinkPreview)
        {
            Physics->PreviewSkeletalMesh = AfterPreview;
            Physics->MarkPackageDirty();
        }
    }
    void Revert(UObject *O) override
    {
        if (LinkMesh)
        {
            CastChecked<USkeletalMesh>(O)->SetPhysicsAsset(nullptr);
            O->GetPackage()->SetDirtyFlag(MeshWasDirty);
        }
        if (LinkPreview)
        {
            // A prior cube or unresolved soft path cannot pass SetPreviewMesh's bone validation.
            Physics->PreviewSkeletalMesh = BeforePreview;
            Physics->GetPackage()->SetDirtyFlag(PhysicsWasDirty);
        }
    }
    void AddReferencedObjects(FReferenceCollector &Collector) override { Collector.AddReferencedObject(Physics); }
    FString ToString() const override { return TEXT("Link vehicle physics asset and skeletal mesh"); }
};

void LinkVehiclePhysics(USkeletalMesh *Mesh, UPhysicsAsset *Physics, const TArray<UObject *> &Created)
{
    if (!Mesh || !Physics || VehicleBodyBone(Mesh->GetRefSkeleton()) == INDEX_NONE ||
        Physics->FindBodyIndex(TEXT("Body")) == INDEX_NONE)
        return;
    for (const auto &Body : Physics->SkeletalBodySetups)
        if (!Body || Mesh->GetRefSkeleton().FindBoneIndex(Body->BoneName) == INDEX_NONE)
            return;

    // PhAT assigns this fallback when opening a legacy asset without a preview.
    static const FSoftObjectPath SkeletalCube(TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
    const bool LinkMesh = !Mesh->GetPhysicsAsset();
    const bool LinkPreview = Physics->PreviewSkeletalMesh.IsNull() || Physics->PreviewSkeletalMesh.ToSoftObjectPath() == SkeletalCube;

    // New objects are retained whole by FCreatedAssetChange, including their links.
    if (LinkMesh && Created.Contains(Mesh))
        Mesh->SetPhysicsAsset(Physics);
    if (LinkPreview && Created.Contains(Physics))
        Physics->SetPreviewMesh(Mesh, false);
    const bool UpdateMesh = LinkMesh && !Created.Contains(Mesh);
    const bool UpdatePreview = LinkPreview && !Created.Contains(Physics);
    if (UpdateMesh || UpdatePreview)
    {
        auto Change = MakeUnique<FVehiclePhysicsLinksChange>(Mesh, Physics, UpdateMesh, UpdatePreview);
        Change->Apply(Mesh);
        if (GUndo)
            GUndo->StoreUndo(Mesh, MoveTemp(Change));
    }
}
bool ClosedConvexSurface(const TArray<FVector> &Points, const TArray<FIntVector> &Faces)
{
    if (Points.Num() < 4 || Faces.Num() < 4)
        return false;
    FVector Center = FVector::ZeroVector;
    FBox Bounds(ForceInit);
    for (const auto &P : Points)
    {
        Center += P;
        Bounds += P;
    }
    Center /= Points.Num();
    const double Tolerance = FMath::Max(1.e-6, Bounds.GetSize().Size() * 2.e-6);
    TMap<FIntPoint, FIntPoint> Edges;
    TSet<int32> Used;
    double Volume6 = 0;
    for (const auto &F : Faces)
    {
        for (int32 I = 0; I < 3; ++I)
            if (!Points.IsValidIndex(F[I]))
                return false;
        const FVector A = Points[F.X], B = Points[F.Y], C = Points[F.Z];
        FVector N;
        Volume6 += FVector::DotProduct(A - Center, FVector::CrossProduct(B - Center, C - Center));
        if (!WyHullFaceNormal(A, B, C, N) || FVector::DotProduct(N, Center - A) > Tolerance)
            return false;
        for (const auto &P : Points)
            if (FVector::DotProduct(N, P - A) > Tolerance)
                return false;
        for (int32 I = 0; I < 3; ++I)
        {
            const int32 X = F[I], Y = F[(I + 1) % 3];
            Used.Add(X);
            auto &E = Edges.FindOrAdd(FIntPoint(FMath::Min(X, Y), FMath::Max(X, Y)), FIntPoint(0, 0));
            ++E.X;
            E.Y += X < Y ? 1 : -1;
        }
    }
    if (Volume6 <= UE_DOUBLE_SMALL_NUMBER || Used.Num() - Edges.Num() + Faces.Num() != 2)
        return false;
    for (const auto &E : Edges)
        if (E.Value.X != 2 || E.Value.Y != 0)
            return false;
    return true;
}
bool BuildConvexSurface(TArray<FVector> &Points, TArray<FIntVector> &Faces, FString &Why)
{
    if (ClosedConvexSurface(Points, Faces))
        return true;
    if (Points.Num() < 4)
    {
        Why = TEXT("三角面引用的顶点少于 4 个。请检查 Max 碰撞网格是否有足够的顶点和厚度。");
        return false;
    }
    UE::Geometry::TConvexHull3<double> Hull;
    Hull.SimplificationSettings.SkipAtHullDistanceAsFraction = 1.e-8;
    if (!Hull.Solve(Points.Num(), [&](int32 I) { return Points[I]; }) || Hull.GetDimension() != 3)
    {
        Why = Hull.GetDimension() < 3
                  ? TEXT("无法找到 4 个不共面的有效顶点。请检查 Max 碰撞网格的厚度；分层生成时也可调整切面高度。")
                  : TEXT("UE 未能从顶点构建凸包。请检查 Max 碰撞网格或重新构建 BodyCollider。");
        return false;
    }
    FVector Center = FVector::ZeroVector;
    for (const auto &P : Points)
        Center += P;
    Center /= Points.Num();
    Faces.Reset();
    for (const auto &F : Hull.GetTriangles())
    {
        FIntVector T(F.A, F.B, F.C);
        if (FVector::DotProduct(FVector::CrossProduct(Points[T.Y] - Points[T.X], Points[T.Z] - Points[T.X]),
                                Center - Points[T.X]) > 0)
            Swap(T.Y, T.Z);
        Faces.Add(T);
    }
    // Validate containment against every referenced input before dropping interior points.
    if (!ClosedConvexSurface(Points, Faces))
    {
        Why = TEXT("重建后的凸包未通过体积、闭合性或包含性检查。请检查 Max 碰撞网格或重新构建 BodyCollider。");
        return false;
    }
    TMap<int32, int32> Remap;
    TArray<FVector> Compact;
    for (auto &F : Faces)
        for (int32 I = 0; I < 3; ++I)
        {
            const int32 Old = F[I];
            if (!Remap.Contains(Old))
                Remap.Add(Old, Compact.Add(Points[Old]));
            F[I] = Remap[Old];
        }
    Points = MoveTemp(Compact);
    return true;
}
JObject ConvexSurfaceJson(const FString &Name, const TArray<FVector>& Points, const TArray<FIntVector>& Faces,
                          const FTransform& Body, const FTransform& Element)
{
    JArray Positions, Triangles;
    Positions.Reserve(Points.Num());
    Triangles.Reserve(Faces.Num());
    for (const auto& P : Points)
        Positions.Add(JA(Vec(Body.TransformPosition(Element.TransformPosition(P)))));
    const bool Reflected = Body.GetDeterminant() * Element.GetDeterminant() < 0;
    for (auto F : Faces)
    {
        if (Reflected)
            Swap(F.Y, F.Z);
        Triangles.Add(JA({JN(F.X), JN(F.Y), JN(F.Z)}));
    }
    auto Shape = MakeShared<FJsonObject>();
    Shape->SetStringField(TEXT("name"), Name);
    Shape->SetArrayField(TEXT("positions"), MoveTemp(Positions));
    Shape->SetArrayField(TEXT("triangles"), MoveTemp(Triangles));
    return Shape;
}
JObject ReadConvex(const FKConvexElem& Elem, const FTransform& Body, FString& Why)
{
    TArray<FVector> Points = Elem.VertexData;
    TArray<FIntVector> Faces;
    // PhAT draws VertexData and IndexData in element space. Cooking can
    // simplify that surface even when the author has made no changes.
    const bool HasEditorVertices = !Points.IsEmpty();
    if (HasEditorVertices)
    {
        if (Elem.IndexData.Num() % 3 == 0)
            for (int32 I = 0; I < Elem.IndexData.Num(); I += 3)
                Faces.Emplace(Elem.IndexData[I], Elem.IndexData[I + 1], Elem.IndexData[I + 2]);
    }
    else if (const auto& Convex = Elem.GetChaosConvexMesh())
    {
        // GetCookInfo already applied the element transform to these points.
        for (int32 I = 0; I < Convex->NumVertices(); ++I)
            Points.Add(FVector(Convex->GetVertex(I)));
    }
    if (!BuildConvexSurface(Points, Faces, Why))
        return nullptr;
    return ConvexSurfaceJson(Elem.GetName().ToString(), Points, Faces, Body,
                             HasEditorVertices ? Elem.GetTransform() : FTransform::Identity);
}

// The editable shape can change in element space without changing a single baked
// point (for example moving its pivot). Keep the editor version outside data.shapes
// so Max continues to compare the world-space collision geometry it actually owns.
FString ConvexSourceRevision(const FKConvexElem& Elem)
{
    FBufferArchive Header;
    FString Name = Elem.GetName().ToString();
    FTransform Transform = Elem.GetTransform();
    int32 Vertices = Elem.VertexData.Num(), Indices = Elem.IndexData.Num();
    Header << Name << Transform << Vertices << Indices;
    FMD5 Digest;
    Digest.Update(Header.GetData(), Header.Num());
    if (Vertices)
        Digest.Update(reinterpret_cast<const uint8*>(Elem.VertexData.GetData()), Vertices * sizeof(FVector));
    if (Indices)
        Digest.Update(reinterpret_cast<const uint8*>(Elem.IndexData.GetData()), Indices * sizeof(int32));
    uint8 Bytes[16];
    Digest.Final(Bytes);
    return BytesToHex(Bytes, UE_ARRAY_COUNT(Bytes));
}

class FPhysicsRead
{
    int32 Cursor = 0, Count = INDEX_NONE;
    FTransform Body;
    JArray Shapes, SourceRevisions, Children;
    TSet<FString> SelectedNames;
    bool bGroup = true;

  public:
    void Select(const FString& Id, bool bIncludeGroup)
    {
        SelectedNames.Add(Id.RightChop(UE_ARRAY_COUNT(WyHullPrefix) - 1));
        bGroup = bIncludeGroup;
    }
    bool Step(UPhysicsAsset* Physics, const FVehicle& Vehicle, JArray& Items)
    {
        int32 BodyIndex = Physics->FindBodyIndex(TEXT("Body"));
        if (!Physics->SkeletalBodySetups.IsValidIndex(BodyIndex))
            return true;
        const USkeletalBodySetup* Setup = Physics->SkeletalBodySetups[BodyIndex];
        if (!Setup)
            return true;
        const auto& Hulls = Setup->AggGeom.ConvexElems;
        auto Unavailable = [&](const FString& Why) {
            if (bGroup)
                Items.Add(JV(Unmatched(TEXT("physics"), TEXT("BodyCollider"), 0, Why)));
            for (const FString& Name : SelectedNames)
            {
                auto Child = Unmatched(TEXT("physicsHull"), Name, 0, Why);
                Child->SetStringField(TEXT("id"), WyHullPrefix + Name);
                Child->SetStringField(TEXT("asset"), Vehicle.Physics());
                Items.Add(JV(Child));
            }
            return true;
        };
        if (Count == INDEX_NONE)
        {
            if (Setup->AggGeom.GetElementCount() != Hulls.Num())
                return Unavailable(TEXT("Body contains non-convex primitive types; explicit conversion is required"));
            if (!SelectedNames.IsEmpty())
            {
                TSet<FName> Seen;
                for (const FKConvexElem& Elem : Hulls)
                {
                    const FName Name = Elem.GetName();
                    if (Name.IsNone() || Seen.Contains(Name))
                        return Unavailable(TEXT("Body 中有未命名或重名的凸包，无法按名称定位单项。"));
                    Seen.Add(Name);
                }
            }
            FReferenceSkeleton Ref;
            const int32 Bone = PhysicsReference(Physics, Vehicle, Ref) ? VehicleBodyBone(Ref) : INDEX_NONE;
            if (Bone == INDEX_NONE)
                return Unavailable(TEXT("Root/Body reference transform is unavailable"));
            Body = BoneTransform(Ref, Bone);
            Count = Hulls.Num();
        }
        if (Hulls.Num() != Count)
            return Unavailable(TEXT("碰撞在读取过程中已改变"));
        if (Cursor < Count)
        {
            const FKConvexElem& Hull = Hulls[Cursor++];
            const FString Name = Hull.GetName().ToString();
            const bool bSelected = SelectedNames.Contains(Name);
            if (!bGroup && !bSelected)
                return false;
            FString Why;
            auto Shape = ReadConvex(Hull, Body, Why);
            if (!Shape && bGroup)
                return Unavailable(FString::Printf(TEXT("碰撞子节点“%s”：%s"), *Name, *Why));
            const auto Source = MakeShared<FJsonValueString>(ConvexSourceRevision(Hull));
            if (bSelected)
            {
                auto Child = Shape ? Item(TEXT("physicsHull"), Name, 0, Shape)
                                   : Unmatched(TEXT("physicsHull"), Name, 0, Why);
                Child->SetStringField(TEXT("id"), WyHullPrefix + Name);
                Child->SetStringField(TEXT("asset"), Vehicle.Physics());
                if (Shape) Child->SetField(TEXT("hullSourceRevision"), Source);
                Children.Add(JV(Child));
            }
            if (bGroup)
            {
                Shapes.Add(JV(Shape));
                SourceRevisions.Add(Source);
            }
            return false;
        }
        Items.Append(MoveTemp(Children));
        if (!bGroup)
            return true;
        auto Data = MakeShared<FJsonObject>();
        Data->SetArrayField(TEXT("shapes"), MoveTemp(Shapes));
        auto Collider = Item(TEXT("physics"), TEXT("BodyCollider"), 0, Data);
        Collider->SetArrayField(TEXT("hullSourceRevisions"), MoveTemp(SourceRevisions));
        Items.Add(JV(Collider));
        return true;
    }
};

bool IsVehicleMeshPart(const FString &Name, bool Skeletal)
{
    if (!Skeletal)
        return WyIsStaticWheelPart(Name);
    static const TSet<FString> BodyParts = {
        TEXT("Body"),     TEXT("DoorModelFL"), TEXT("DoorModelFR"), TEXT("DoorWindowFL"), TEXT("DoorWindowFR"),
        TEXT("Engine"),   TEXT("FrontKit"),    TEXT("RearKit"),     TEXT("Hood"),         TEXT("Interior"),
        TEXT("MirrorFL"), TEXT("MirrorFR"),    TEXT("SeatFL"),      TEXT("SeatFR"),       TEXT("Sidepedals"),
        TEXT("Spoiler"),  TEXT("SteerWheel")};
    return BodyParts.Contains(WyVehiclePartBase(Name));
}
struct FStaticMeshMatch
{
    UStaticMesh *Mesh = nullptr;
    int32 ConflictLods = 0;
    bool bCompiling = false;
};
FStaticMeshMatch MatchStaticMesh(const FVehicle& V, const FString& Part, bool bWaitForBuild = true)
{
    // A redirector left behind by an editor rename is not a second mesh.
    const auto MeshAt = [](const FString &Package) -> UStaticMesh *
    {
        auto *Mesh = Cast<UStaticMesh>(FindAsset(Package));
        return Mesh && Mesh->GetOutermost()->GetFName() == FName(*Package) ? Mesh : nullptr;
    };
    auto *Current = MeshAt(V.StaticMesh(Part));
    auto *Legacy = MeshAt(V.Base / TEXT("StaticMesh") / Part);
    if (Current && Legacy)
    {
        if (!bWaitForBuild && (Current->IsCompiling() || Legacy->IsCompiling()))
            return {nullptr, 0, true};
        TArray<UStaticMesh *> Wait = {Current, Legacy};
        FStaticMeshCompilingManager::Get().FinishCompilation(Wait);
        return {nullptr, FMath::Max3(1, Current->GetNumSourceModels(), Legacy->GetNumSourceModels())};
    }
    return {Current ? Current : Legacy, 0};
}
FString StaticMeshConflict(const FString &Part)
{
    return FString::Printf(TEXT("同一车辆目录内存在 SM_%s 和 %s 两个静态网格，无法唯一匹配 Max 部件。"), *Part, *Part);
}
bool SplitMeshId(const FString& Id, int32& Lod, FString& Part)
{
    int32 Separator;
    if (!Id.StartsWith(TEXT("LOD"), ESearchCase::CaseSensitive) || !Id.FindChar(TCHAR('_'), Separator) ||
        Separator <= 3)
        return false;
    const FString Digits = Id.Mid(3, Separator - 3);
    if (!Digits.IsNumeric() || Digits.Len() > 5)
        return false;
    Lod = FCString::Atoi(*Digits);
    Part = Id.Mid(Separator + 1);
    return !Part.IsEmpty();
}

// A LOD is traversed once for all selected parts. Only selected vertices and their
// face corners become JSON. The cursor contains IDs and owned output, never a
// UObject attribute view, OBJ pointer, or UE iterator borrowed from a previous tick.
class FLodRead
{
    int32 Lod, Cursor = 0;
    FString StaticPart, Package;
    FWyMeshSlotScopes Scopes;
    FWyMeshSlotReader Slots;
    FPartOwnership Mapping;
    TArray<TUniquePtr<FPartPayload>> Parts;
    enum class EPass
    {
        Ownership,
        Slots,
        CreateParts,
        Vertices,
        Faces,
        Finish
    };
    EPass Pass;
    FString FirstBulkId;
    int32 InitialLods = 0;
    const FMeshDescription* Identity = nullptr; // comparison only between ticks
    int32 VertexCount = 0, FaceCount = 0, VertexSpan = 0, FaceSpan = 0;

  public:
    FLodRead(int32 L, const FString& Part, const FString& Asset)
        : Lod(L), StaticPart(Part), Package(Asset), Pass(Part.IsEmpty() ? EPass::Ownership : EPass::Slots)
    {
    }

    FString BulkId(USkeletalMesh* Skin, UStaticMesh* Static) const
    {
        const auto* Bulk = Skin ? Skin->GetSourceModel(Lod).GetMeshDescriptionBulkData()
                                : Static->GetSourceModel(Lod).GetMeshDescriptionBulkData();
        return Bulk && !Bulk->IsEmpty() ? Bulk->GetUnversionedIdString() : FString();
    }

    bool CanResume(USkeletalMesh* Skin, UStaticMesh* Static, int32 NumLods) const
    {
        return !Identity || (NumLods == InitialLods && Lod < NumLods && BulkId(Skin, Static) == FirstBulkId);
    }

    bool Step(UObject* Object, const FVehicle& Vehicle, const FWyAssetReadScope& Scope, JArray& Out, FString& Error)
    {
        auto* Skin = Cast<USkeletalMesh>(Object);
        auto* Static = Cast<UStaticMesh>(Object);
        if (!Skin && !Static)
        {
            Error = TEXT("资源在读取过程中已移除");
            return true;
        }
        const FMeshDescription* M = Skin ? Skin->GetMeshDescription(Lod) : Static->GetMeshDescription(Lod);
        const FString Prefix = FString::Printf(TEXT("LOD%d_"), Lod);
        const auto Want = [&](const FString& Id) { return Scope.ItemIds.IsEmpty() || Scope.ItemIds.Contains(Id); };
        const FString Kind = Skin ? TEXT("skeletalPart") : TEXT("staticMesh");
        auto Unmapped = [&](const FString& Reason) {
            if (!Skin)
            {
                Out.Add(JV(Unmatched(Kind, Prefix + StaticPart, Lod, Reason)));
                return;
            }
            if (Scope.ItemIds.IsEmpty())
            {
                Out.Add(JV(Unmatched(Kind, Prefix + TEXT("Unmapped"), Lod, Reason)));
                return;
            }
            for (const FString& Id : Scope.ItemIds)
                if (Id.StartsWith(Prefix) && !IsVehicleMeshPart(Id.Mid(Prefix.Len()), false))
                    Out.Add(JV(Unmatched(Kind, Id, Lod, Reason)));
        };
        if (!M)
        {
            if (Identity)
                Error = TEXT("网格源在读取过程中已移除");
            else
                Unmapped(TEXT("LOD has no source MeshDescription"));
            return true;
        }
        if (!Identity)
        {
            Identity = M;
            InitialLods = Skin ? Skin->GetNumSourceModels() : Static->GetNumSourceModels();
            FirstBulkId = BulkId(Skin, Static);
            VertexCount = M->Vertices().Num();
            FaceCount = M->Triangles().Num();
            VertexSpan = M->Vertices().GetArraySize();
            FaceSpan = M->Triangles().GetArraySize();
        }
        if (M != Identity || VertexCount != M->Vertices().Num() || FaceCount != M->Triangles().Num() ||
            VertexSpan != M->Vertices().GetArraySize() || FaceSpan != M->Triangles().GetArraySize())
        {
            Error = TEXT("网格源在读取过程中已改变，请重新读取");
            return true;
        }
        if (Pass == EPass::Ownership)
        {
            if (!Mapping.Step(*M))
                return false;
            if (!Mapping.Why.IsEmpty())
            {
                Unmapped(Mapping.Why);
                return true;
            }
            Pass = EPass::Slots;
        }
        if (Pass == EPass::Slots)
        {
            if (!Slots.Step(Object, Lod, *M))
                return false;
            Pass = EPass::CreateParts;
        }
        if (Pass == EPass::CreateParts)
        {
            Scopes = WyLoadSlotScopes(Object);
            const int32 NumParts = Skin ? Mapping.Names.Num() : 1;
            Parts.SetNum(NumParts);
            for (int32 P = 0; P < NumParts; ++P)
            {
                FString Name = Skin ? Mapping.Names[P] : StaticPart;
                if (Skin && Name.StartsWith(TEXT("LOD")) && !Name.StartsWith(Prefix))
                {
                    if (Want(Name))
                        Out.Add(JV(Unmatched(Kind, Name, Lod, TEXT("Source part name disagrees with LOD"))));
                    continue;
                }
                if (!Name.StartsWith(Prefix))
                    Name = Prefix + Name;
                if (!Want(Name))
                    continue;
                if (Skin && !IsVehicleMeshPart(Name.Mid(Prefix.Len()), true))
                {
                    Out.Add(JV(Unmatched(Kind, Name, Lod, TEXT("No vehicle part rule for this source name"))));
                    continue;
                }
                Parts[P] = MakeUnique<FPartPayload>(Name, Skin != nullptr, Lod, *M, Slots.View, Scopes.Find(Name));
            }
            if (!Parts.ContainsByPredicate([](const auto& P) { return P.IsValid(); }))
                return true;
            Pass = EPass::Vertices;
        }
        const FStaticMeshConstAttributes Attributes(*M);
        // Monitor the time budget between batches. A face may emit several dozen
        // values for seams, UV channels, tangent handedness, colors and materials.
        if (Pass == EPass::Vertices)
        {
            const int32 End = FMath::Min(Cursor + 128, VertexSpan);
            for (; Cursor < End; ++Cursor)
            {
                const FVertexID V(Cursor);
                if (!M->IsVertexValid(V))
                    continue;
                const int32* Owner = Skin ? Mapping.Owners.Find(V) : nullptr;
                if (Skin && !Owner)
                {
                    Error = TEXT("网格归属在读取过程中已改变");
                    return true;
                }
                if (auto* P = Parts[Skin ? *Owner : 0].Get())
                    P->Vertex(V, Attributes, *M, Skin ? &Skin->GetRefSkeleton() : nullptr);
            }
            if (Cursor == VertexSpan)
            {
                Cursor = 0;
                Pass = EPass::Faces;
            }
            return false;
        }
        if (Pass == EPass::Faces)
        {
            const int32 End = FMath::Min(Cursor + 64, FaceSpan);
            for (; Cursor < End; ++Cursor)
            {
                const FTriangleID T(Cursor);
                if (!M->IsTriangleValid(T))
                    continue;
                const auto V = M->GetTriangleVertices(T);
                const int32* Owner = Skin ? Mapping.Owners.Find(V[0]) : nullptr;
                if (Skin && !Owner)
                {
                    Error = TEXT("网格归属在读取过程中已改变");
                    return true;
                }
                if (auto* P = Parts[Skin ? *Owner : 0].Get())
                {
                    if (!P->Indices.Contains(V[0]) || !P->Indices.Contains(V[1]) || !P->Indices.Contains(V[2]))
                    {
                        Error = TEXT("网格拓扑在读取过程中已改变");
                        return true;
                    }
                    P->Face(T, Attributes, *M);
                }
            }
            if (Cursor == FaceSpan)
                Pass = EPass::Finish;
            return false;
        }
        for (auto& P : Parts)
            if (P)
            {
                auto Item = P->Finish(Vehicle);
                Item->SetStringField(TEXT("asset"), Package);
                Out.Add(JV(Item));
            }
        return true;
    }
};

class FVehicleReadJob final : public IWyVehicleReadJob
{
    FVehicle Vehicle;
    FWyAssetReadScope Scope;
    TSharedPtr<FJsonObject> Result;
    JArray Items;
    enum class EKind
    {
        Skeleton,
        SkeletalMesh,
        StaticMesh,
        Physics
    };
    struct FAssetWork
    {
        EKind Kind;
        FString Package;
        FString Part;
    };
    TArray<FAssetWork> Queue;
    int32 AssetIndex = 0, LodIndex = 0;
    TWeakObjectPtr<UObject> ActiveMesh;
    FSoftObjectPath ActivePath;
    bool AssetStarted = false;
    TUniquePtr<FLodRead> Reader;
    FPhysicsRead Hulls;
    FScopedSlowTask* Progress = nullptr;
    int32 ReportedAsset = INDEX_NONE;
    double LastProgressTick = 0.;

    void NextAsset()
    {
        ++AssetIndex;
        LodIndex = 0;
        ActiveMesh.Reset();
        AssetStarted = false;
        Reader.Reset();
    }
    bool WantsLod(int32 Index, const FString& Part) const
    {
        if (Scope.Lod.IsSet() && Scope.Lod.GetValue() != Index)
            return false;
        if (Scope.ItemIds.IsEmpty())
            return true;
        for (const FString& Id : Scope.ItemIds)
        {
            int32 L;
            FString Name;
            if (SplitMeshId(Id, L, Name) && L == Index &&
                (Part.IsEmpty() ? !IsVehicleMeshPart(Name, false) : Name == Part))
                return true;
        }
        return false;
    }
    void CollectAssets()
    {
        const bool All = Scope.ItemIds.IsEmpty() && (Scope.bFullVehicle || !Scope.Package.IsEmpty());
        bool WantRoot = All || Scope.ItemIds.Contains(TEXT("Root"));
        bool WantSkin = All, WantPhysics = All || Scope.ItemIds.Contains(TEXT("BodyCollider"));
        TSet<FString> StaticParts;
        for (const FString& Id : Scope.ItemIds)
        {
            if (WyIsHullId(Id))
            {
                WantPhysics = true;
                Hulls.Select(Id, Scope.ItemIds.Contains(TEXT("BodyCollider")));
                continue;
            }
            int32 L;
            FString Part;
            if (!SplitMeshId(Id, L, Part))
                continue;
            if (IsVehicleMeshPart(Part, false))
                StaticParts.Add(Part);
            else
                WantSkin = true;
        }
        auto PackageIs = [&](const FString& Name) { return Scope.Package.IsEmpty() || Scope.Package == Name; };
        WantRoot &= Scope.Package.IsEmpty() || FPaths::GetPath(Scope.Package) == Vehicle.Base / TEXT("Skeleton");
        WantPhysics &= PackageIs(Vehicle.Physics());
        if (WantRoot || WantPhysics)
            Vehicle.SkeletonPath = ResolveSkeletonPath(Vehicle);
        if (WantRoot && PackageIs(Vehicle.SkeletonPath))
            Queue.Add({EKind::Skeleton, Vehicle.SkeletonPath, {}});
        if (WantSkin && PackageIs(Vehicle.Skeletal()))
            Queue.Add({EKind::SkeletalMesh, Vehicle.Skeletal(), {}});
        if (All)
        {
            if (Scope.Package.IsEmpty())
            {
                TArray<FAssetData> Assets;
                FAssetRegistryModule::GetRegistry().GetAssetsByPath(FName(*(Vehicle.Base / TEXT("StaticMesh"))), Assets,
                                                                    false);
                for (const FAssetData& Asset : Assets)
                {
                    auto Part = WyStaticMeshPartName(Asset.AssetName.ToString());
                    if (IsVehicleMeshPart(Part, false))
                        StaticParts.Add(MoveTemp(Part));
                }
            }
            else if (FPaths::GetPath(Scope.Package) == Vehicle.Base / TEXT("StaticMesh"))
            {
                auto Part = WyStaticMeshPartName(FPackageName::GetLongPackageAssetName(Scope.Package));
                if (IsVehicleMeshPart(Part, false))
                    StaticParts.Add(MoveTemp(Part));
            }
        }
        auto Ordered = StaticParts.Array();
        Ordered.Sort();
        for (const FString& Part : Ordered)
            if (PackageIs(Vehicle.StaticMesh(Part)) || PackageIs(Vehicle.Base / TEXT("StaticMesh") / Part))
                Queue.Add({EKind::StaticMesh, Vehicle.StaticMesh(Part), Part});
        if (WantPhysics && PackageIs(Vehicle.Physics()))
            Queue.Add({EKind::Physics, Vehicle.Physics(), {}});
    }
    void Finish()
    {
        Result = MakeShared<FJsonObject>();
        Result->SetBoolField(TEXT("ok"), true);
        Result->SetBoolField(TEXT("empty"), Items.IsEmpty());
        Result->SetArrayField(TEXT("items"), MoveTemp(Items));
        JArray Paths;
        for (bool Animation : {false, true})
            Paths.Add(MakeShared<FJsonValueString>(TEXT("Content") + Vehicle.Blueprint(Animation).RightChop(5) +
                                                   TEXT(".uasset")));
        Result->SetArrayField(TEXT("blueprintPaths"), MoveTemp(Paths));
    }

  public:
    FVehicleReadJob(const JObject& Request, const FWyAssetReadScope& InScope) : Scope(InScope)
    {
        if (!Request || !WyAssets::Vehicle(Request, Vehicle))
            Result = Error(TEXT("Invalid vehicle type/name/variant"));
        else
            CollectAssets();
    }
    int32 AssetCount() const
    {
        return Queue.Num();
    }
    void ReportTo(FScopedSlowTask& InProgress)
    {
        Progress = &InProgress;
    }
    bool Step(double Deadline) override
    {
        check(IsInGameThread());
        bool CheckGeneration = Reader.IsValid();
        auto Interrupted = [&](const FString& Why) {
            Result = Error(Why);
            Result->SetBoolField(TEXT("retry"), true);
        };
        while (!Result && FPlatformTime::Seconds() < Deadline)
        {
            if (AssetIndex >= Queue.Num())
            {
                Finish();
                break;
            }
            const auto& Work = Queue[AssetIndex];
            if (Progress)
            {
                if (ReportedAsset != AssetIndex)
                {
                    ReportedAsset = AssetIndex;
                    Progress->EnterProgressFrame(
                        1.f, FText::Format(LOCTEXT("ReadAsset", "读取 {0}"),
                                           FText::FromString(FPackageName::GetLongPackageAssetName(Work.Package))));
                }
                const double Now = FPlatformTime::Seconds();
                if (Now - LastProgressTick > 0.1)
                {
                    Progress->TickProgress();
                    LastProgressTick = Now;
                }
            }
            if (Work.Kind == EKind::Skeleton)
            {
                if (auto* S = Cast<USkeleton>(FindAsset(Work.Package)))
                {
                    auto O = Item(TEXT("skeleton"), TEXT("Root"), 0, ReadBones(S->GetReferenceSkeleton()));
                    O->SetStringField(TEXT("asset"), Work.Package);
                    Items.Add(JV(O));
                }
                NextAsset();
                continue;
            }
            if (Work.Kind == EKind::Physics)
            {
                auto* Phys = Cast<UPhysicsAsset>(FindAsset(Work.Package));
                if (!Phys || Hulls.Step(Phys, Vehicle, Items))
                    NextAsset();
                continue;
            }
            if (!AssetStarted)
            {
                if (Work.Kind == EKind::StaticMesh)
                {
                    const auto Match = MatchStaticMesh(Vehicle, Work.Part, Deadline == DBL_MAX);
                    if (Match.bCompiling)
                        return false;
                    if (Match.ConflictLods)
                    {
                        for (int32 L = 0; L < Match.ConflictLods; ++L)
                            if (WantsLod(L, Work.Part))
                            {
                                const auto Name = FString::Printf(TEXT("LOD%d_%s"), L, *Work.Part);
                                auto O = Unmatched(TEXT("staticMesh"), Name, L, StaticMeshConflict(Work.Part));
                                O->SetBoolField(TEXT("assetConflict"), true);
                                Items.Add(JV(O));
                            }
                        NextAsset();
                        continue;
                    }
                    ActiveMesh = Match.Mesh;
                }
                else
                    ActiveMesh = Cast<USkeletalMesh>(FindAsset(Work.Package));
                if (!ActiveMesh.IsValid())
                {
                    NextAsset();
                    continue;
                }
                ActivePath = FSoftObjectPath(ActiveMesh.Get());
                AssetStarted = true;
            }
            auto* Obj = ActiveMesh.Get();
            auto* Skin = Cast<USkeletalMesh>(Obj);
            auto* Static = Cast<UStaticMesh>(Obj);
            if ((!Skin && !Static) || (CheckGeneration && ActivePath.ResolveObject() != Obj))
            {
                Interrupted(TEXT("网格在读取过程中已被替换或移除"));
                break;
            }
            if (Skin ? Skin->IsCompiling() : Static->IsCompiling())
            {
                if (Deadline < DBL_MAX)
                    return false;
                if (Skin)
                {
                    TArray<USkinnedAsset*> Wait = {Skin};
                    FSkinnedAssetCompilingManager::Get().FinishCompilation(Wait);
                }
                else
                {
                    TArray<UStaticMesh*> Wait = {Static};
                    FStaticMeshCompilingManager::Get().FinishCompilation(Wait);
                }
            }
            const int32 Count = Skin ? Skin->GetNumSourceModels() : Static->GetNumSourceModels();
            if (CheckGeneration)
            {
                CheckGeneration = false;
                if (!Reader->CanResume(Skin, Static, Count))
                {
                    Interrupted(TEXT("网格 LOD 在读取过程中已被重新提交或移除"));
                    break;
                }
            }
            if (LodIndex >= Count)
            {
                NextAsset();
                continue;
            }
            if (!Reader)
            {
                if (!WantsLod(LodIndex, Work.Part))
                {
                    ++LodIndex;
                    continue;
                }
                Reader = MakeUnique<FLodRead>(LodIndex, Work.Part, Obj->GetOutermost()->GetName());
            }
            FString Why;
            if (Reader->Step(Obj, Vehicle, Scope, Items, Why))
            {
                if (!Why.IsEmpty())
                {
                    Interrupted(Why);
                    break;
                }
                Reader.Reset();
                ++LodIndex;
            }
        }
        return Result.IsValid();
    }
    TSharedPtr<FJsonObject> GetResult() const override
    {
        return Result;
    }
};

struct FMeshState
{
    TArray<FMeshDescription> Lods;
    FReferenceSkeleton Ref;
    FWyMeshSlotScopes MaterialScopes;
    FMeshSectionInfoMap Sections, OriginalSections;
    TArray<FStaticMaterial> StaticMaterials;
    TArray<FSkeletalMaterial> SkeletalMaterials;
    TSet<int32> ChangedLods;
    TMap<int32, TArray<int32>> GeneratedSections;
    bool SlotsCompacted = false;
    TArray<FMeshBuildSettings> StaticBuild;
    TArray<FPerPlatformFloat> StaticScreenSizes;
    bool bAutoStaticScreenSize = false;
    int32 FirstNewStaticFarLod = INDEX_NONE;
    TArray<FSkeletalMeshLODInfo> SkeletalLodInfo;
    TObjectPtr<USkeleton> Skeleton = nullptr;
    bool Dirty = false;
};

// Preserve valid project/platform thresholds. If the next one is missing or
// unreachable, follow UE's half-size progression below the preceding LOD.
FPerPlatformFloat DescendingScreenSize(FPerPlatformFloat Size, const FPerPlatformFloat& Previous)
{
    auto BelowPrevious = [](float Value, float Prior)
    {
        return Value > 0.f && Value < Prior ? Value : Prior * 0.5f;
    };
    const float Configured = Size.Default;
    Size.Default = BelowPrevious(Configured, Previous.Default);
    for (auto& Pair : Size.PerPlatform)
    {
        const float* Prior = Previous.PerPlatform.Find(Pair.Key);
        Pair.Value = BelowPrevious(Pair.Value, Prior ? *Prior : Previous.Default);
    }
    for (const auto& Prior : Previous.PerPlatform)
        if (!Size.PerPlatform.Contains(Prior.Key))
            Size.PerPlatform.Add(Prior.Key, BelowPrevious(Configured, Prior.Value));
    return Size;
}

// ScreenSize belongs to the LOD being entered. LOD0 is the fallback, with
// an editor value above LOD1 so editing the thresholds will not clamp LOD1.
FPerPlatformFloat NewLodScreenSize(int32 Lod, const FPerPlatformFloat& Previous,
                                   const USkeletalMeshLODSettings* SkeletalDefaults)
{
    if (Lod == 0)
        return UStaticMesh::ComputeLODScreenSize(0);
    FPerPlatformFloat Size;
    if (Lod <= 2)
    {
        const float Boundary = Lod == 1 ? 1.1f : 0.7f;
        // The static scene visibility pass includes equality on the coarser LOD.
        Size.Default = SkeletalDefaults ? Boundary : std::nextafter(Boundary, 0.f);
    }
    else if (SkeletalDefaults && Lod < SkeletalDefaults->GetNumberOfSettings())
        Size = SkeletalDefaults->GetSettingsForLODLevel(Lod).ScreenSize;
    return Lod == 1 ? Size : DescendingScreenSize(Size, Previous);
}

FMeshState Capture(UObject *Object)
{
    FMeshState S;
    S.Dirty = Object->GetOutermost()->IsDirty();
    S.MaterialScopes = WyLoadSlotScopes(Object);
    if (auto *M = Cast<UStaticMesh>(Object))
    {
        TArray<UStaticMesh *> Wait = {M};
        FStaticMeshCompilingManager::Get().FinishCompilation(Wait);
        S.StaticMaterials = M->GetStaticMaterials();
        S.Sections = M->GetSectionInfoMap();
        S.OriginalSections = M->GetOriginalSectionInfoMap();
        S.bAutoStaticScreenSize = M->GetAutoComputeLODScreenSize();
        for (int32 I = 0; I < M->GetNumSourceModels(); ++I)
        {
            auto *D = M->GetMeshDescription(I);
            S.Lods.Add(D ? *D : FMeshDescription());
            if (!D || !D->Triangles().Num())
            {
                auto& Raw = S.GeneratedSections.Add(I);
                if (const auto* Render = M->GetRenderData(); Render && Render->LODResources.IsValidIndex(I))
                    for (const auto& Section : Render->LODResources[I].Sections) Raw.Add(Section.MaterialIndex);
            }
            S.StaticBuild.Add(M->GetSourceModel(I).BuildSettings);
            S.StaticScreenSizes.Add(M->GetSourceModel(I).ScreenSize);
        }
    }
    if (auto *M = Cast<USkeletalMesh>(Object))
    {
        TArray<USkinnedAsset *> Wait = {M};
        FSkinnedAssetCompilingManager::Get().FinishCompilation(Wait);
        S.Ref = M->GetRefSkeleton();
        S.Skeleton = M->GetSkeleton();
        S.SkeletalMaterials = M->GetMaterials();
        const int32 Count = FMath::Max(M->GetNumSourceModels(), M->GetLODNum());
        for (int32 I = 0; I < Count; ++I)
        {
            auto *D = I < M->GetNumSourceModels() ? M->GetMeshDescription(I) : nullptr;
            S.Lods.Add(D ? *D : FMeshDescription());
            if (!D || !D->Triangles().Num())
            {
                auto& Raw = S.GeneratedSections.Add(I);
                if (const auto* Model = M->GetImportedModel(); Model && Model->LODModels.IsValidIndex(I))
                    for (const auto& Section : Model->LODModels[I].Sections) Raw.Add(Section.MaterialIndex);
            }
            S.SkeletalLodInfo.Add(M->GetLODInfo(I) ? *M->GetLODInfo(I) : FSkeletalMeshLODInfo());
        }
    }
    return S;
}
void FinishStaticLodBuild(UStaticMesh* Mesh)
{
    TArray<UStaticMesh*> Wait = {Mesh};
    FStaticMeshCompilingManager::Get().FinishCompilation(Wait);
    // Without an RHI the renderer skips InitResources, which normally resolves
    // the LOD thresholds. Use the same headless path as UStaticMesh post-load.
    if (!FApp::CanEverRender())
        if (auto* Render = Mesh->GetRenderData())
            Render->ResolveSectionInfo(Mesh);
}

void ApplyMesh(UObject *Object, FMeshState &S)
{
    WyStoreSlotScopes(Object, S.MaterialScopes);
    if (auto *M = Cast<UStaticMesh>(Object))
    {
        M->SetNumSourceModels(S.Lods.Num());
        const bool bComputeFarLods = S.FirstNewStaticFarLod != INDEX_NONE;
        M->SetAutoComputeLODScreenSize(S.bAutoStaticScreenSize || bComputeFarLods);
        M->GetStaticMaterials() = S.StaticMaterials;
        M->GetSectionInfoMap() = S.Sections;
        M->GetOriginalSectionInfoMap() = S.OriginalSections;
        for (int32 I = 0; I < S.Lods.Num(); ++I)
            if (S.ChangedLods.Contains(I))
            {
                M->GetSourceModel(I).BuildSettings = S.StaticBuild[I];
                M->GetSourceModel(I).ScreenSize = S.StaticScreenSizes[I];
                M->CreateMeshDescription(I, FMeshDescription(S.Lods[I]));
                M->CommitMeshDescription(I);
            }
        if (!S.Lods.IsEmpty())
        {
            M->Build(true);
            FinishStaticLodBuild(M);
            if (bComputeFarLods)
            {
                // The first build has the geometric deviation needed by UE's auto
                // thresholds. Keep its far levels when switching to manual sizes.
                if (const auto* Render = M->GetRenderData())
                    for (int32 I = S.FirstNewStaticFarLod; I < S.Lods.Num() && Render->LODResources.IsValidIndex(I); ++I)
                    {
                        S.StaticScreenSizes[I] = DescendingScreenSize(Render->ScreenSize[I], S.StaticScreenSizes[I - 1]);
                        M->GetSourceModel(I).ScreenSize = S.StaticScreenSizes[I];
                    }
                M->SetAutoComputeLODScreenSize(false);
                S.FirstNewStaticFarLod = INDEX_NONE; // Redo reuses the resolved thresholds.
            }
        }
        M->PostEditChange();
        if (!S.Lods.IsEmpty() && !FApp::CanEverRender())
            FinishStaticLodBuild(M);
    }
    if (auto *M = Cast<USkeletalMesh>(Object))
    {
        M->SetRefSkeleton(S.Ref);
        M->SetSkeleton(S.Skeleton);
        M->GetMaterials() = S.SkeletalMaterials;
        M->SetNumSourceModels(S.Lods.Num());
        // CommitMeshDescription updates the imported LOD's bulk-data identity.
        // New source LODs need their imported-model slot before that commit.
        auto *Imported = M->GetImportedModel();
        while (Imported->LODModels.Num() < S.Lods.Num())
            Imported->LODModels.Add(new FSkeletalMeshLODModel());
        if (Imported->LODModels.Num() > S.Lods.Num())
            Imported->LODModels.RemoveAt(S.Lods.Num(), Imported->LODModels.Num() - S.Lods.Num());
        if (S.SlotsCompacted)
        {
            M->InvalidateDeriveDataCacheGUID();
            for (const auto& Lod : S.GeneratedSections)
            {
                auto& Sections = Imported->LODModels[Lod.Key].Sections;
                *M->GetLODInfo(Lod.Key) = S.SkeletalLodInfo[Lod.Key];
                for (int32 I = 0; I < Sections.Num() && Lod.Value.IsValidIndex(I); ++I)
                    Sections[I].MaterialIndex = Lod.Value[I];
            }
        }
        FBox Bounds(ForceInit);
        for (int32 I = 0; I < S.Lods.Num(); ++I)
            if (S.ChangedLods.Contains(I))
            {
                *M->GetLODInfo(I) = S.SkeletalLodInfo[I];
                M->CreateMeshDescription(I, FMeshDescription(S.Lods[I]));
                M->CommitMeshDescription(I);
                if (I == 0)
                    for (auto V : S.Lods[I].Vertices().GetElementIDs())
                        Bounds += FVector(S.Lods[I].GetVertexPositions()[V]);
            }
        if (Bounds.IsValid)
            M->SetImportedBounds(FBoxSphereBounds(Bounds));
        M->CalculateInvRefMatrices();
        if (!S.Lods.IsEmpty())
        {
            M->Build();
            TArray<USkinnedAsset *> Wait = {M};
            FSkinnedAssetCompilingManager::Get().FinishCompilation(Wait);
        }
        M->PostEditChange();
        if (!S.Lods.IsEmpty())
        {
            TArray<USkinnedAsset *> Wait = {M};
            FSkinnedAssetCompilingManager::Get().FinishCompilation(Wait);
            const auto *Render = M->GetResourceForRendering();
            for (int32 L : S.ChangedLods)
                if (S.Lods.IsValidIndex(L))
                {
                    const uint32 Vertices =
                        Render && Render->LODRenderData.IsValidIndex(L) ? Render->LODRenderData[L].GetNumVertices() : 0;
                    UE_LOG(LogTemp, Display,
                           TEXT("WyVehicle bridge built %s LOD%d: source triangles=%d render vertices=%u"),
                           *M->GetPathName(), L, S.Lods[L].Triangles().Num(), Vertices);
                }
        }
    }
    Object->GetOutermost()->SetDirtyFlag(S.Dirty);
}
class FMeshChange final : public FCommandChange
{
    FMeshState Before, After;

  public:
    FMeshChange(FMeshState A, FMeshState B) : Before(MoveTemp(A)), After(MoveTemp(B))
    {
        Before.ChangedLods = After.ChangedLods;
        Before.SlotsCompacted = After.SlotsCompacted;
    }
    void Apply(UObject *O) override
    {
        ApplyMesh(O, After);
    }
    void Revert(UObject *O) override
    {
        ApplyMesh(O, Before);
    }
    void AddReferencedObjects(FReferenceCollector& Collector) override
    {
        for (auto* State : {&Before, &After})
        {
            Collector.AddReferencedObject(State->Skeleton);
            for (auto& Slot : State->StaticMaterials)
                Collector.AddReferencedObject(Slot.MaterialInterface);
            for (auto& Slot : State->SkeletalMaterials)
                Collector.AddReferencedObject(Slot.MaterialInterface);
        }
    }
    FString ToString() const override
    {
        return TEXT("WyVehicle mesh scope synchronization");
    }
};
bool ApplySkeleton(USkeleton *Skeleton, const FReferenceSkeleton &Ref)
{
    auto *Temporary = NewObject<USkeletalMesh>(GetTransientPackage());
    Temporary->SetRefSkeleton(Ref);
    TMap<FName, EBoneTranslationRetargetingMode::Type> Retargeting;
    const auto &Old = Skeleton->GetReferenceSkeleton();
    for (int32 I = 0; I < Old.GetNum(); ++I)
        Retargeting.Add(Old.GetBoneName(I), Skeleton->GetBoneTranslationRetargetingMode(I));
    if (!Skeleton->RecreateBoneTree(Temporary))
        return false;
    const auto &Updated = Skeleton->GetReferenceSkeleton();
    for (int32 I = 0; I < Updated.GetNum(); ++I)
        if (auto *Mode = Retargeting.Find(Updated.GetBoneName(I)))
            Skeleton->SetBoneTranslationRetargetingMode(I, *Mode, false);
    Skeleton->PostEditChange();
    Skeleton->MarkPackageDirty();
    return true;
}
class FSkeletonChange final : public FCommandChange
{
    FReferenceSkeleton Before, After;
    bool BeforeDirty;

  public:
    FSkeletonChange(const FReferenceSkeleton &A, const FReferenceSkeleton &B, bool Dirty)
        : Before(A), After(B), BeforeDirty(Dirty)
    {
    }
    void Apply(UObject *O) override
    {
        ApplySkeleton(CastChecked<USkeleton>(O), After);
    }
    void Revert(UObject *O) override
    {
        ApplySkeleton(CastChecked<USkeleton>(O), Before);
        O->GetOutermost()->SetDirtyFlag(BeforeDirty);
    }
    FString ToString() const override
    {
        return TEXT("WyVehicle whole skeleton synchronization");
    }
};
void ApplyPhysics(UPhysicsAsset *Asset, const FKAggregateGeom &Shapes, bool Exists, bool Dirty)
{
    int32 Index = Asset->FindBodyIndex(TEXT("Body"));
    if (!Exists)
    {
        if (Asset->SkeletalBodySetups.IsValidIndex(Index))
            Asset->SkeletalBodySetups.RemoveAt(Index);
    }
    else
    {
        USkeletalBodySetup *Body =
            Asset->SkeletalBodySetups.IsValidIndex(Index) ? Asset->SkeletalBodySetups[Index].Get() : nullptr;
        if (!Body)
        {
            Body = NewObject<USkeletalBodySetup>(Asset, NAME_None, RF_Transactional);
            Body->BoneName = TEXT("Body");
            Body->PhysicsType = PhysType_Simulated;
            Body->CollisionTraceFlag = CTF_UseSimpleAsComplex;
            Asset->SkeletalBodySetups.Add(Body);
        }
        Body->AggGeom = Shapes;
        Body->InvalidatePhysicsData();
        Body->CreatePhysicsMeshes();
    }
    Asset->UpdateBodySetupIndexMap();
    Asset->UpdateBoundsBodiesArray();
    Asset->PostEditChange();
    Asset->GetOutermost()->SetDirtyFlag(Dirty);
}
class FPhysicsChange final : public FCommandChange
{
    FKAggregateGeom Before, After;
    bool BeforeExists, BeforeDirty;

  public:
    FPhysicsChange(const FKAggregateGeom &A, const FKAggregateGeom &B, bool Exists, bool Dirty)
        : Before(A), After(B), BeforeExists(Exists), BeforeDirty(Dirty)
    {
    }
    void Apply(UObject *O) override
    {
        ApplyPhysics(CastChecked<UPhysicsAsset>(O), After, true, true);
    }
    void Revert(UObject *O) override
    {
        ApplyPhysics(CastChecked<UPhysicsAsset>(O), Before, BeforeExists, BeforeDirty);
    }
    FString ToString() const override
    {
        return TEXT("WyVehicle Body collision group synchronization");
    }
};
class FCreatedAssetChange final : public FCommandChange
{
    FString PackageName, Name;
    bool OldDirty;

  public:
    explicit FCreatedAssetChange(UObject *O, bool Dirty)
        : PackageName(O->GetOutermost()->GetName()), Name(O->GetName()), OldDirty(Dirty)
    {
    }
    void Apply(UObject *O) override
    {
        O->Rename(*Name, CreatePackage(*PackageName), REN_DontCreateRedirectors | REN_NonTransactional);
        O->SetFlags(RF_Public | RF_Standalone);
        FAssetRegistryModule::AssetCreated(O);
        O->MarkPackageDirty();
    }
    void Revert(UObject *O) override
    {
        auto *Package = O->GetOutermost();
        FAssetRegistryModule::AssetDeleted(O);
        O->ClearFlags(RF_Public | RF_Standalone);
        const FName TemporaryName = MakeUniqueObjectName(GetTransientPackage(), O->GetClass(), O->GetFName());
        O->Rename(*TemporaryName.ToString(), GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
        Package->SetDirtyFlag(OldDirty);
    }
    FString ToString() const override
    {
        return TEXT("WyVehicle asset creation");
    }
};

struct FPlan
{
    FString Path, Kind;
    UObject *Object = nullptr;
    FMeshState Mesh;
    TMap<int32, FName> PendingMaterials;
    TSet<int32> BakedSectionLods, NamedLods;
    FKAggregateGeom Shapes;
    bool bPartialPhysicsInitialized = false;
    bool New = false;
};
template<typename MaterialType>
bool PrepareSlots(FPlan& P, FMeshInput& Input, TArray<MaterialType>& Materials, const FString& Scope,
                  const FVehicle& Vehicle, FWyVehicleMaterialPlan& Plan, TArray<FName>& ImportedNames, FString& Why)
{
    TMap<FName, int32> Named, Empty;
    for (int32 I = 0; I < Materials.Num(); ++I)
    {
        const auto& M = Materials[I];
        ImportedNames.Add(M.ImportedMaterialSlotName.IsNone() ? M.MaterialSlotName : M.ImportedMaterialSlotName);
        const FName Display = M.MaterialSlotName;
        if (const FName* Binding = P.PendingMaterials.Find(I))
            Named.FindOrAdd(*Binding, I);
        else if (M.MaterialInterface)
        {
            const FString Package = M.MaterialInterface->GetOutermost()->GetName();
            const FString MaxName = WyMaxMaterialSlotName(Display, Package, Vehicle.Base, Vehicle.Name);
            const FString Expected = Vehicle.Base / TEXT("MaterialInstance") / WyVehicleMaterialAssetName(Vehicle.Name, MaxName);
            if (Package.Equals(Expected, ESearchCase::IgnoreCase))
                Named.FindOrAdd(FName(*MaxName), I);
        }
        else
            Empty.FindOrAdd(Display, I);
    }
    auto Append = [&](FName Display)
    {
        FName Imported = Display;
        for (int32 Suffix = 1; ImportedNames.Contains(Imported); ++Suffix)
            Imported = FName(*FString::Printf(TEXT("WyVehicleSlot_%d_%d"), Materials.Num(), Suffix));
        auto& Slot = Materials.AddDefaulted_GetRef();
        Slot.MaterialSlotName = Display;
        Slot.ImportedMaterialSlotName = Imported;
        return ImportedNames.Add(Imported);
    };
    if (!Input.HasNamedSlots)
    {
        int32 Required = 1;
        for (int32 Id : Input.MaterialIds)
            Required = FMath::Max(Required, Id + 1);
        while (ImportedNames.Num() < Required)
            Append(FName(*FString::Printf(TEXT("Material_%d"), ImportedNames.Num())));
        P.Mesh.MaterialScopes.Remove(Scope);
        return true;
    }

    auto& ScopeSlots = P.Mesh.MaterialScopes.FindOrAdd(Scope);
    ScopeSlots.Reset();
    TSet<int32> AllIds(Input.MaterialIds);
    auto Ids = AllIds.Array();
    Ids.Sort();
    TMap<int32, int32> LocalToGlobal;
    for (int32 Id : Ids)
    {
        const FString* Name = Input.SlotNames.Find(Id);
        int32 Index;
        if (Name && !Name->IsEmpty())
        {
            if (!WyPlanVehicleMaterial(Vehicle.Base, Vehicle.Name, *Name, Plan, Why))
                return false;
            const FName Desired(**Name);
            if (const int32* Found = Named.Find(Desired))
                Index = *Found;
            else
            {
                Index = Append(Desired);
                Named.Add(Desired, Index);
            }
            P.PendingMaterials.Add(Index, Desired);
        }
        else if (const int32* Found = Empty.Find(WyUnassignedMaterialSlot))
            Index = *Found;
        else
        {
            Index = Append(WyUnassignedMaterialSlot);
            Empty.Add(WyUnassignedMaterialSlot, Index);
        }
        if (Index > MAX_uint16)
        {
            Why = TEXT("UE mesh exceeds 65536 material slots");
            return false;
        }
        ScopeSlots.Add(Id, ImportedNames[Index]);
        LocalToGlobal.Add(Id, Index);
    }
    Input.LocalFaceIds = Input.MaterialIds;
    for (int32& Id : Input.MaterialIds)
        Id = LocalToGlobal.FindChecked(Id);
    return true;
}

// FLODUtilities::AdjustImportDataFaceMaterialIndex only translates imported slot
// names for LOD0. Give higher skeletal LODs the actual asset slot index in source.
bool AlignSkeletalLODGroups(FMeshDescription& Mesh, const TArray<FName>& Slots, FString& Why)
{
    auto Names = FStaticMeshAttributes(Mesh).GetPolygonGroupMaterialSlotNames();
    TMap<FPolygonGroupID, int32> Targets;
    int32 Highest = 0;
    for (auto Group : Mesh.PolygonGroups().GetElementIDs())
    {
        if (!Mesh.GetNumPolygonGroupTriangles(Group))
            continue;
        int32 Target = Slots.IndexOfByKey(Names[Group]);
        if (Target == INDEX_NONE)
        {
            Why = TEXT("Cannot resolve existing skeletal LOD polygon group: ") + Names[Group].ToString();
            return false;
        }
        Targets.Add(Group, Target);
        Highest = FMath::Max(Highest, Target);
    }
    while (Mesh.PolygonGroups().Num() <= Highest)
        Mesh.CreatePolygonGroup();
    for (auto Polygon : Mesh.Polygons().GetElementIDs())
    {
        const auto Old = Mesh.GetPolygonPolygonGroup(Polygon);
        const FPolygonGroupID Target(Targets.FindChecked(Old));
        if (Old != Target)
            Mesh.SetPolygonPolygonGroup(Polygon, Target);
    }
    for (int32 I = Mesh.PolygonGroups().Num() - 1; I > Highest; --I)
        Mesh.DeletePolygonGroup(FPolygonGroupID(I));
    for (int32 I = 0; I <= Highest; ++I)
        Names[FPolygonGroupID(I)] = Slots[I];
    return true;
}

void SetStaticSectionMaterials(FMeshState& State, int32 Lod, const TArray<FName>& Slots)
{
    const FMeshDescription& Description = State.Lods[Lod];
    const auto Names = FStaticMeshConstAttributes(Description).GetPolygonGroupMaterialSlotNames();
    int32 Section = 0;
    for (auto Group : Description.PolygonGroups().GetElementIDs())
    {
        const int32 Global = Slots.IndexOfByKey(Names[Group]);
        if (Global == INDEX_NONE)
            continue;
        for (auto* Map : {&State.Sections, &State.OriginalSections})
        {
            auto Info = Map->Get(Lod, Section);
            Info.MaterialIndex = Global;
            Map->Set(Lod, Section, Info);
        }
        ++Section;
    }
    for (auto* Map : {&State.Sections, &State.OriginalSections})
    {
        const int32 OldCount = Map->GetSectionNumber(Lod);
        for (int32 I = Section; I < OldCount; ++I)
            Map->Remove(Lod, I);
    }
}

// Mesh slots are shared by every part and LOD. Compact once, after staging the whole batch.
template<typename MaterialType>
bool CompactMaterialSlots(FPlan& P, TArray<MaterialType>& Materials, FString& Why)
{
    auto& S = P.Mesh;
    const bool Skeletal = P.Kind == TEXT("skeletalPart");
    TArray<FName> Names;
    TMap<FName, int32> ByName;
    for (const auto& M : Materials)
    {
        FName Name = M.ImportedMaterialSlotName.IsNone() ? M.MaterialSlotName : M.ImportedMaterialSlotName;
        ByName.FindOrAdd(Name, Names.Add(Name));
    }
    TMap<int32, FWyMeshSlotView> Overrides;
    TArray<TArray<int32>> Sections;
    Sections.SetNum(S.Lods.Num());
    TSet<int32> Used;
    for (int32 L = 0; L < S.Lods.Num(); ++L)
    {
        auto& Indices = Sections[L];
        auto& Mesh = S.Lods[L];
        if (const auto* Raw = S.GeneratedSections.Find(L))
        {
            Indices = *Raw;
            if (Skeletal)
                for (int32 I = 0; I < Indices.Num(); ++I)
                {
                    const auto& Map = S.SkeletalLodInfo[L].LODMaterialMap;
                    if (Map.IsValidIndex(I) && Materials.IsValidIndex(Map[I])) Indices[I] = Map[I];
                }
        }
        else if (Skeletal && !P.NamedLods.Contains(L) && P.Object && !S.SkeletalLodInfo[L].LODMaterialMap.IsEmpty())
        {
            auto& View = Overrides.Add(L, WyMeshSlotView(P.Object, L, Mesh));
            TMap<FPolygonGroupID, int32> OverriddenFaces;
            TSet<int32> Effective;
            for (const auto& T : View.FaceOverrides)
            {
                ++OverriddenFaces.FindOrAdd(Mesh.GetTrianglePolygonGroup(T.Key));
                Effective.Add(T.Value);
            }
            for (const auto& G : View.Groups)
                if (Mesh.GetNumPolygonGroupTriangles(G.Key) > OverriddenFaces.FindRef(G.Key)) Effective.Add(G.Value);
            Indices = Effective.Array();
        }
        else
        {
            const auto GroupNames = FStaticMeshConstAttributes(Mesh).GetPolygonGroupMaterialSlotNames();
            for (auto G : Mesh.PolygonGroups().GetElementIDs())
                if (Mesh.GetNumPolygonGroupTriangles(G))
                {
                    const auto* Named = ByName.Find(GroupNames[G]);
                    const int32 Default = (L == 0 && Named) ? *Named : G.GetValue();
                    Indices.Add(Skeletal ? Default : S.Sections.Get(L, Indices.Num()).MaterialIndex);
                }
        }
        for (int32 I : Indices)
        {
            if (!Materials.IsValidIndex(I))
            {
                Why = FString::Printf(TEXT("LOD%d contains an unresolved material section"), L);
                return false;
            }
            Used.Add(I);
        }
    }
    if (Used.Num() == Materials.Num()) return true;
    TArray<FName> Kept;
    TArray<int32> Remap;
    Remap.Init(INDEX_NONE, Materials.Num());
    TMap<int32, FName> Bindings;
    TArray<MaterialType> KeptMaterials;
    for (int32 I = 0; I < Names.Num(); ++I)
        if (Used.Contains(I))
        {
            Remap[I] = Kept.Add(Names[I]);
            KeptMaterials.Add(Materials[I]);
            if (const auto* Pending = P.PendingMaterials.Find(I)) Bindings.Add(Remap[I], *Pending);
        }
    for (int32 L = 0; L < S.Lods.Num(); ++L)
    {
        auto& Mesh = S.Lods[L];
        const auto& Indices = Sections[L];
        auto* Raw = S.GeneratedSections.Find(L);
        if (auto* View = Overrides.Find(L))
        {
            if (!WyBakeSkeletalSectionOverrides(Mesh, *View, Why)) return false;
            S.SkeletalLodInfo[L].LODMaterialMap.Reset();
            S.ChangedLods.Add(L);
        }
        else if (!Raw)
        {
            auto GroupNames = FStaticMeshAttributes(Mesh).GetPolygonGroupMaterialSlotNames();
            int32 Section = 0;
            for (auto G : Mesh.PolygonGroups().GetElementIDs())
                if (Mesh.GetNumPolygonGroupTriangles(G))
                {
                    const FName Name = Names[Indices[Section++]];
                    if (GroupNames[G] != Name)
                    {
                        GroupNames[G] = Name;
                        S.ChangedLods.Add(L);
                    }
                }
        }
        if (Skeletal && Raw)
        {
            auto& Map = S.SkeletalLodInfo[L].LODMaterialMap;
            for (int32& I : Map) I = Used.Contains(I) ? Remap[I] : INDEX_NONE;
            for (int32 I = 0; I < Raw->Num(); ++I)
                (*Raw)[I] = Remap[Used.Contains((*Raw)[I]) ? (*Raw)[I] : Indices[I]];
        }
        else if (Skeletal && L > 0)
        {
            if (!AlignSkeletalLODGroups(Mesh, Kept, Why)) return false;
            S.ChangedLods.Add(L);
        }
        else if (!Skeletal)
            for (int32 I = 0; I < Indices.Num(); ++I)
            {
                auto Current = S.Sections.Get(L, I), Original = S.OriginalSections.Get(L, I);
                Current.MaterialIndex = Remap[Indices[I]];
                Original.MaterialIndex = Used.Contains(Original.MaterialIndex) ? Remap[Original.MaterialIndex] : Current.MaterialIndex;
                S.Sections.Set(L, I, Current);
                S.OriginalSections.Set(L, I, Original);
            }
    }
    for (auto& Scope : S.MaterialScopes)
        for (auto It = Scope.Value.CreateIterator(); It; ++It)
            if (!ByName.Contains(It.Value()) || !Used.Contains(ByName.FindChecked(It.Value()))) It.RemoveCurrent();
    S.SlotsCompacted = true;
    Materials = MoveTemp(KeptMaterials);
    P.PendingMaterials = MoveTemp(Bindings);
    return true;
}

// Shared by FKConvexElem creation and the asset-free Max selection command.
bool DecodeConvexSurface(const JArray &Positions, const JArray &Triangles, const FTransform &Frame,
                         TArray<FVector> &Points, TArray<FIntVector> &Faces, FString &Why, bool StrictNumeric = false)
{
    TArray<double> V;
    TArray<FVector> Input;
    Input.Reserve(Positions.Num());
    for (const auto &P : Positions)
    {
        if (!Numbers(P, 3, V, StrictNumeric))
        {
            Why = TEXT("碰撞顶点必须是三个有效的坐标数值。");
            return false;
        }
        Input.Add(Frame.InverseTransformPosition(FVector(V[0], V[1], V[2])));
    }
    TBitArray<> Used(false, Input.Num());
    Faces.Reserve(Triangles.Num());
    const bool Mirrored = Frame.GetDeterminant() < 0;
    for (const auto &T : Triangles)
    {
        if (!Numbers(T, 3, V, StrictNumeric))
        {
            Why = TEXT("碰撞三角面必须包含三个顶点索引。");
            return false;
        }
        FIntVector F;
        for (int32 K = 0; K < 3; ++K)
        {
            if (V[K] < 0 || V[K] >= Input.Num() || FMath::FloorToDouble(V[K]) != V[K])
            {
                Why = TEXT("碰撞三角面的顶点索引无效。");
                return false;
            }
            F[K] = int32(V[K]);
            Used[F[K]] = true;
        }
        if (Mirrored)
            Swap(F.Y, F.Z);
        Faces.Add(F);
    }
    // Ignore isolated vertices and retain input ordering for an already-valid convex mesh.
    TArray<int32> Remap;
    Remap.SetNumUninitialized(Input.Num());
    for (int32 I = 0; I < Input.Num(); ++I)
        if (Used[I])
            Remap[I] = Points.Add(Input[I]);
    for (auto &F : Faces)
        for (int32 K = 0; K < 3; ++K)
            F[K] = Remap[F[K]];
    return BuildConvexSurface(Points, Faces, Why);
}

bool ConvexShapes(const JObject &Data, const FReferenceSkeleton &Ref, FKAggregateGeom &Out, FString &Why)
{
    const int32 Bone = VehicleBodyBone(Ref);
    const JArray *Shapes = nullptr;
    if (Bone < 0 || !Data->TryGetArrayField(TEXT("shapes"), Shapes) || Shapes->Num() > 512)
    {
        Why = TEXT("Body reference bone and valid shapes are required");
        return false;
    }
    const FTransform Body = BoneTransform(Ref, Bone);
    TSet<FString> Names;
    for (const auto &Value : *Shapes)
    {
        const JObject *Shape = nullptr;
        const JArray *Positions = nullptr, *Triangles = nullptr;
        FString Name;
        if (!Value->TryGetObject(Shape) || !(*Shape)->TryGetStringField(TEXT("name"), Name) || Name.IsEmpty() ||
            Names.Contains(Name) || !(*Shape)->TryGetArrayField(TEXT("positions"), Positions) ||
            !(*Shape)->TryGetArrayField(TEXT("triangles"), Triangles) ||
            Positions->Num() > 100000 || Triangles->IsEmpty() || Triangles->Num() > 200000)
        {
            Why = TEXT("Invalid or duplicate collision mesh");
            return false;
        }
        Names.Add(Name);
        TArray<FIntVector> Faces;
        FKConvexElem Elem;
        Elem.SetName(FName(*Name));
        FString HullError;
        if (!DecodeConvexSurface(*Positions, *Triangles, Body, Elem.VertexData, Faces, HullError))
        {
            Why = FString::Printf(TEXT("碰撞子节点“%s”：%s"), *Name, *HullError);
            return false;
        }
        for (const auto &F : Faces)
        {
            Elem.IndexData.Add(F.X);
            Elem.IndexData.Add(F.Y);
            Elem.IndexData.Add(F.Z);
        }
        // UpdateElemBox also discards IndexData and re-triangulates the hull.
        // These validated faces are the editor surface that Max will read back.
        Elem.ElemBox = FBox(Elem.VertexData);
        Out.ConvexElems.Add(MoveTemp(Elem));
    }
    return true;
}

// Preserve PhAT-only flags and the existing element-space pivot when replacing
// geometry. The wire mesh has already been converted into Body bone space.
bool PatchConvex(FKAggregateGeom& Shapes, FKConvexElem& Replacement, FString& Why)
{
    FKConvexElem* Existing = Shapes.ConvexElems.FindByPredicate([&](const FKConvexElem& E) {
        return E.GetName() == Replacement.GetName();
    });
    if (!Existing)
    {
        if (Shapes.ConvexElems.Num() >= 512)
        {
            Why = TEXT("Body 碰撞凸包已达到 512 个上限。");
            return false;
        }
        Shapes.ConvexElems.Add(Replacement);
        return true;
    }
    if (!Existing->GetName().ToString().Equals(Replacement.GetName().ToString(), ESearchCase::CaseSensitive))
    {
        Why = TEXT("目标凸包已有仅大小写不同的名称，请先统一两端命名。");
        return false;
    }
    const FTransform Pivot = Existing->GetTransform();
    if (Pivot.GetScale3D().GetAbsMin() <= UE_SMALL_NUMBER)
    {
        Why = TEXT("目标凸包缩放为零，无法保留其局部坐标。");
        return false;
    }
    for (FVector& P : Replacement.VertexData)
        P = Pivot.InverseTransformPosition(P);
    if (Pivot.GetDeterminant() < 0)
        for (int32 I = 0; I < Replacement.IndexData.Num(); I += 3)
            Swap(Replacement.IndexData[I + 1], Replacement.IndexData[I + 2]);
    Existing->VertexData = MoveTemp(Replacement.VertexData);
    Existing->IndexData = MoveTemp(Replacement.IndexData);
    Existing->ElemBox = FBox(Existing->VertexData);
    Existing->ResetChaosConvexMesh();
    return true;
}
bool RemapSkin(FMeshState &State, const FReferenceSkeleton &NewRef, FString &Why)
{
    bool Same = State.Ref.GetRawBoneNum() == NewRef.GetRawBoneNum();
    if (Same)
        for (int32 I = 0; I < NewRef.GetRawBoneNum(); ++I)
            if (State.Ref.GetBoneName(I) != NewRef.GetBoneName(I) ||
                State.Ref.GetParentIndex(I) != NewRef.GetParentIndex(I) ||
                !State.Ref.GetRefBonePose()[I].Equals(NewRef.GetRefBonePose()[I], 0))
            {
                Same = false;
                break;
            }
    if (Same)
        return true;
    for (int32 L = 0; L < State.Lods.Num(); ++L)
    {
        auto &M = State.Lods[L];
        if (M.Vertices().Num() == 0)
            continue;
        State.ChangedLods.Add(L);
        FSkeletalMeshAttributes A(M);
        for (auto V : M.Vertices().GetElementIDs())
        {
            TArray<UE::AnimationCore::FBoneWeight> Weights;
            for (auto W : A.GetVertexSkinWeights().Get(V))
            {
                int32 Old = W.GetBoneIndex();
                if (Old < 0 || Old >= State.Ref.GetNum())
                {
                    Why = TEXT("Existing skin bone index is invalid");
                    return false;
                }
                int32 New = NewRef.FindBoneIndex(State.Ref.GetBoneName(Old));
                if (New < 0)
                {
                    Why = TEXT("Cannot remove a bone still used by an existing mesh");
                    return false;
                }
                Weights.Emplace(New, W.GetWeight());
            }
            A.GetVertexSkinWeights().Set(V, Weights);
        }
    }
    // The engine only refreshes source bone metadata automatically when the bone
    // count changes. Explicit Root edits may change poses or parents at equal count.
    for (int32 L : State.ChangedLods)
    {
        FSkeletalMeshAttributes A(State.Lods[L]);
        A.Register(true);
        A.Bones().Reset(NewRef.GetRawBoneNum());
        auto Names = A.GetBoneNames();
        auto Parents = A.GetBoneParentIndices();
        auto Poses = A.GetBonePoses();
        for (int32 I = 0; I < NewRef.GetRawBoneNum(); ++I)
        {
            const auto B = A.CreateBone();
            Names.Set(B, NewRef.GetRawRefBoneInfo()[I].Name);
            Parents.Set(B, NewRef.GetRawRefBoneInfo()[I].ParentIndex);
            Poses.Set(B, NewRef.GetRawRefBonePose()[I]);
        }
    }
    State.Ref = NewRef;
    return true;
}
JObject Write(const JObject &R, const FVehicle &V)
{
    bool CreateBlueprints = false;
    R->TryGetBoolField(TEXT("createVehicleBlueprints"), CreateBlueprints);
    const JArray *Items = nullptr;
    if (!R->TryGetArrayField(TEXT("items"), Items) || Items->IsEmpty() || Items->Num() > 4096)
        return Error(TEXT("write requires nonempty items"));
    FScopedSlowTask Progress(CreateBlueprints ? 14.f : 12.f, LOCTEXT("WriteAssets", "写入车辆资源"));
    Progress.Visibility = ESlowTaskVisibility::ForceVisible;
    Progress.EnterProgressFrame(1.f, LOCTEXT("CheckSkeleton", "检查载具骨骼与输入列表"));
    FString Why;
    FReferenceSkeleton Ref;
    bool WriteSkeleton = false, HaveRef = false, NeedsRef = false;
    const JObject *Supplied = nullptr;
    auto *ExistingSkeleton = Cast<USkeleton>(FindAsset(V.SkeletonPath));
    auto *ExistingMesh = Cast<USkeletalMesh>(FindAsset(V.Skeletal()));
    if (ExistingSkeleton)
    {
        Ref = ExistingSkeleton->GetReferenceSkeleton();
        HaveRef = true;
    }
    if (ExistingMesh)
    {
        Ref = ExistingMesh->GetRefSkeleton();
        HaveRef = true;
    }
    TSet<FString> Ids;
    TArray<JObject> Input;
    for (const auto &Value : *Items)
    {
        const JObject *O = nullptr;
        FString Id, Kind;
        bool Unmapped = false;
        if (!Value->TryGetObject(O) || !(*O)->TryGetStringField(TEXT("id"), Id) ||
            !(*O)->TryGetStringField(TEXT("kind"), Kind) || Ids.Contains(Id))
            return Error(TEXT("Invalid or duplicate item identity"));
        Ids.Add(Id);
        (*O)->TryGetBoolField(TEXT("unmatched"), Unmapped);
        if (Unmapped)
            return Error(TEXT("Unmatched items cannot be overwritten"));
        Input.Add(*O);
        NeedsRef |= Kind == TEXT("skeletalPart") || Kind == TEXT("physics") || Kind == TEXT("physicsHull");
        if (Kind == TEXT("skeleton"))
        {
            const JObject *D = nullptr;
            if (Id != TEXT("Root") || !(*O)->TryGetObjectField(TEXT("data"), D) || !ParseBones(*D, Ref, Why))
                return Error(Why.IsEmpty() ? TEXT("Invalid Root item") : Why);
            WriteSkeleton = true;
            HaveRef = true;
        }
    }
    if (NeedsRef && !HaveRef && R->TryGetObjectField(TEXT("skeleton"), Supplied))
    {
        const JObject *D = nullptr;
        if (!(*Supplied)->TryGetObjectField(TEXT("data"), D) || !ParseBones(*D, Ref, Why))
            return Error(Why);
        HaveRef = true;
        WriteSkeleton = true;
    }
    FWyVehicleMaterialPlan MaterialPlan;
    TArray<FPlan> Plans;
    auto GetPlan = [&](const FString &Path, const FString &Kind) -> FPlan &
    {
        for (auto &P : Plans)
            if (P.Path == Path)
                return P;
        auto &P = Plans.AddDefaulted_GetRef();
        P.Path = Path;
        P.Kind = Kind;
        P.Object = FindAsset(Path);
        P.New = !P.Object;
        if (P.Object)
            P.Mesh = Capture(P.Object);
        P.Mesh.Dirty = true;
        return P;
    };
    Input.StableSort(
        [](const JObject &A, const JObject &B)
        {
            double L = 0, R = 0;
            A->TryGetNumberField(TEXT("lod"), L);
            B->TryGetNumberField(TEXT("lod"), R);
            return L < R;
        });
    const float WorkPerItem = 4.f / Input.Num();
    for (const auto &O : Input)
    {
        FString Kind, Name, Id;
        O->TryGetStringField(TEXT("kind"), Kind);
        O->TryGetStringField(TEXT("name"), Name);
        O->TryGetStringField(TEXT("id"), Id);
        Progress.EnterProgressFrame(WorkPerItem, FText::Format(LOCTEXT("PreparePart", "校验并准备 {0}"), FText::FromString(Id)));
        const JObject *Data = nullptr;
        if (!O->TryGetObjectField(TEXT("data"), Data))
            return Error(TEXT("Item data missing"));
        if (Kind == TEXT("skeleton"))
            continue;
        const bool bHull = Kind == TEXT("physicsHull");
        if (bHull || Kind == TEXT("physics"))
        {
            if (!HaveRef || (!bHull && Id != TEXT("BodyCollider")))
                return Error(TEXT("BodyCollider requires the target skeleton or request.skeleton"));
            auto &P = GetPlan(V.Physics(), TEXT("physics"));
            if (P.Object && !Cast<UPhysicsAsset>(P.Object))
                return Error(TEXT("PhysicsAsset path is occupied by another class"));
            USkeletalBodySetup* ExistingBody = nullptr;
            if (P.Object)
            {
                auto* Asset = CastChecked<UPhysicsAsset>(P.Object);
                const int32 Index = Asset->FindBodyIndex(TEXT("Body"));
                if (Asset->SkeletalBodySetups.IsValidIndex(Index))
                    ExistingBody = Asset->SkeletalBodySetups[Index].Get();
                if (ExistingBody && ExistingBody->AggGeom.GetElementCount() != ExistingBody->AggGeom.ConvexElems.Num())
                    return Error(TEXT("Existing non-convex Body shapes require explicit mapping/conversion"));
            }
            if (bHull)
            {
                FString ShapeName;
                if (Ids.Contains(TEXT("BodyCollider")) || Name.IsEmpty() || Name.Len() >= NAME_SIZE ||
                    FName(*Name).IsNone() || !Id.Equals(WyHullPrefix + Name, ESearchCase::CaseSensitive) ||
                    !(*Data)->TryGetStringField(TEXT("name"), ShapeName) || !ShapeName.Equals(Name, ESearchCase::CaseSensitive))
                    return Error(TEXT("凸包名称无效，或同时选择了碰撞组和子项。"));
                if (!P.bPartialPhysicsInitialized)
                {
                    if (ExistingBody)
                    {
                        TSet<FName> Seen;
                        for (const FKConvexElem& Elem : ExistingBody->AggGeom.ConvexElems)
                        {
                            if (Elem.GetName().IsNone() || Seen.Contains(Elem.GetName()))
                                return Error(TEXT("Body 中有未命名或重名的凸包，无法按名称定位单项。"));
                            Seen.Add(Elem.GetName());
                        }
                        P.Shapes = ExistingBody->AggGeom;
                    }
                    P.bPartialPhysicsInitialized = true;
                }
                auto Single = MakeShared<FJsonObject>();
                Single->SetArrayField(TEXT("shapes"), {JV(*Data)});
                FKAggregateGeom Prepared;
                if (!ConvexShapes(Single, Ref, Prepared, Why) || !PatchConvex(P.Shapes, Prepared.ConvexElems[0], Why))
                    return Error(Why);
            }
            else if (!ConvexShapes(*Data, Ref, P.Shapes, Why))
                return Error(Why);
            continue;
        }
        if (Kind != TEXT("staticMesh") && Kind != TEXT("skeletalPart"))
            return Error(TEXT("Unknown item kind"));
        int32 Lod;
        if (!IntegerField(O, TEXT("lod"), Lod, 0, 7))
            return Error(TEXT("Invalid mesh LOD"));
        const FString Prefix = FString::Printf(TEXT("LOD%d_"), Lod);
        FString Part = Name;
        if (Id != Name || !Part.RemoveFromStart(Prefix) || !SafeSegment(Part))
            return Error(TEXT("Mesh identity must be its original LODn_part node name"));
        const bool Skel = Kind == TEXT("skeletalPart");
        if (!IsVehicleMeshPart(Part, Skel))
            return Error(TEXT("No vehicle part rule for: ") + Part);
        if (Skel && !HaveRef)
            return Error(TEXT("SkeletalMesh requires the target skeleton or request.skeleton"));
        FString Path = V.Skeletal();
        if (!Skel)
        {
            const FStaticMeshMatch Match = MatchStaticMesh(V, Part);
            if (Match.ConflictLods)
                return Error(StaticMeshConflict(Part));
            Path = Match.Mesh ? Match.Mesh->GetOutermost()->GetName() : V.StaticMesh(Part);
        }
        auto &P = GetPlan(Path, Kind);
        if (!Skel && P.Object && P.Object->GetOutermost()->GetFName() != FName(*Path))
            return Error(TEXT("目标包已重定向至其他资源：") + Path);
        if (P.Object && ((Skel && !Cast<USkeletalMesh>(P.Object)) || (!Skel && !Cast<UStaticMesh>(P.Object))))
            return Error(TEXT("Mesh path is occupied by another class"));
        if (Skel)
        {
            if (P.Mesh.Lods.IsEmpty())
                P.Mesh.Ref = Ref;
            else if (!RemapSkin(P.Mesh, Ref, Why))
                return Error(Why);
        }
        FMeshInput Mesh;
        if (!ParseMesh(*Data, Skel ? &Ref : nullptr, Mesh, Why))
            return Error(Name + TEXT(": ") + Why);
        if (Lod > P.Mesh.Lods.Num())
            return Error(TEXT("Create LODs in sequence; a preceding source LOD is missing"));
        if (Lod < P.Mesh.Lods.Num() && P.Mesh.Lods[Lod].Vertices().Num() == 0)
            return Error(TEXT("Selected LOD has no editable source description; generated LODs are not overwritten"));
        if (Lod == P.Mesh.Lods.Num())
        {
            P.Mesh.Lods.AddDefaulted();
            if (Skel)
            {
                auto& Infos = P.Mesh.SkeletalLodInfo;
                const auto* Existing = Cast<USkeletalMesh>(P.Object);
                const auto* Settings = Existing ? Existing->GetDefaultLODSetting() : GetDefault<USkeletalMeshLODSettings>();
                const FPerPlatformFloat Size = NewLodScreenSize(Lod, Lod ? Infos.Last().ScreenSize : FPerPlatformFloat(), Settings);
                Infos.AddDefaulted_GetRef().ScreenSize = Size;
            }
            else
            {
                auto& Sizes = P.Mesh.StaticScreenSizes;
                Sizes.Add(NewLodScreenSize(Lod, Lod ? Sizes.Last() : FPerPlatformFloat(), nullptr));
                if (Lod >= 3 && !P.Mesh.bAutoStaticScreenSize && P.Mesh.FirstNewStaticFarLod == INDEX_NONE)
                    P.Mesh.FirstNewStaticFarLod = Lod;
                P.Mesh.StaticBuild.AddDefaulted();
            }
        }
        P.Mesh.ChangedLods.Add(Lod);
        if (Skel)
        {
            auto &Info = P.Mesh.SkeletalLodInfo[Lod];
            auto &Reduction = Info.ReductionSettings;
            Reduction.BaseLOD = Lod;
            Reduction.TerminationCriterion = SMTC_NumOfTriangles;
            Reduction.NumOfTrianglesPercentage = Reduction.NumOfVertPercentage = 1.0f;
            Reduction.MaxNumOfTriangles = Reduction.MaxNumOfVerts = MAX_uint32;
            Reduction.MaxNumOfTrianglesPercentage = Reduction.MaxNumOfVertsPercentage = MAX_uint32;
            Reduction.MaxDeviationPercentage = 0.0f;
            Info.bHasBeenSimplified = false;
            auto &B = Info.BuildSettings;
            B.bRecomputeNormals = B.bRecomputeTangents = B.bRemoveDegenerates = false;
            B.bUseFullPrecisionUVs = B.bUseHighPrecisionTangentBasis = true;
        }
        else
        {
            auto &B = P.Mesh.StaticBuild[Lod];
            B.bRecomputeNormals = B.bRecomputeTangents = B.bRemoveDegenerates = B.bGenerateLightmapUVs = false;
            B.bUseFullPrecisionUVs = B.bUseHighPrecisionTangentBasis = true;
        }
        TArray<FName> Slots;
        if (!(Skel ? PrepareSlots(P, Mesh, P.Mesh.SkeletalMaterials, Name, V, MaterialPlan, Slots, Why)
                   : PrepareSlots(P, Mesh, P.Mesh.StaticMaterials, Name, V, MaterialPlan, Slots, Why)))
            return Error(Name + TEXT(": ") + Why);
        // A skeletal LOD section may be shared by several Max parts. Bake effective
        // assignments into the staged source before replacing just one of those parts.
        if (Skel && Mesh.HasNamedSlots && !P.BakedSectionLods.Contains(Lod) &&
            !P.Mesh.SkeletalLodInfo[Lod].LODMaterialMap.IsEmpty() && P.Object)
        {
            auto& Description = P.Mesh.Lods[Lod];
            if (!WyBakeSkeletalSectionOverrides(Description, WyMeshSlotView(P.Object, Lod, Description), Why))
                return Error(Name + TEXT(": ") + Why);
            P.Mesh.SkeletalLodInfo[Lod].LODMaterialMap.Reset();
            P.BakedSectionLods.Add(Lod);
        }
        FString SourcePart = Name;
        if (Skel && P.Mesh.Lods[Lod].Vertices().Num() > 0)
        {
            TMap<FVertexID, int32> Owners;
            TArray<FString> Parts;
            if (!PartOwners(P.Mesh.Lods[Lod], Owners, Parts, Why))
                return Error(Name + TEXT(": ") + Why);
            if (Parts.Contains(Part) && Parts.Contains(Name))
                return Error(TEXT("Ambiguous legacy part names"));
            if (Parts.Contains(Part))
                SourcePart = Part;
        }
        if (!ReplaceMesh(P.Mesh.Lods[Lod], Mesh, SourcePart, Skel, Slots, Why))
            return Error(Name + TEXT(": ") + Why);
        if (Skel && Lod > 0 && Mesh.HasNamedSlots && !AlignSkeletalLODGroups(P.Mesh.Lods[Lod], Slots, Why))
            return Error(Name + TEXT(": ") + Why);
        if (Mesh.HasNamedSlots)
            P.NamedLods.Add(Lod);
        if (!Skel && Mesh.HasNamedSlots)
            SetStaticSectionMaterials(P.Mesh, Lod, Slots);
    }
    for (auto& P : Plans)
        if (!P.NamedLods.IsEmpty() &&
            !(P.Kind == TEXT("skeletalPart") ? CompactMaterialSlots(P, P.Mesh.SkeletalMaterials, Why)
                                             : CompactMaterialSlots(P, P.Mesh.StaticMaterials, Why)))
            return Error(P.Path + TEXT(": ") + Why);
    Progress.EnterProgressFrame(1.f, LOCTEXT("CheckDependencies", "检查目标资源和依赖"));
    if (WriteSkeleton)
    {
        if (UObject *Occupant = FindAsset(V.SkeletonPath))
            if (!Cast<USkeleton>(Occupant))
                return Error(TEXT("Skeleton path is occupied by another class"));
        if (ExistingMesh)
        {
            auto &P = GetPlan(V.Skeletal(), TEXT("skeletalPart"));
            if (!RemapSkin(P.Mesh, Ref, Why))
                return Error(Why);
        }
    }
    auto MeshPlan = [&](const FString &Path) -> FPlan *
    {
        return Plans.FindByPredicate([&](const FPlan &P) { return P.Path == Path; });
    };
    FPlan *BodyMesh = MeshPlan(V.Skeletal()), *BodyPhysics = MeshPlan(V.Physics());
    struct FAxlePlan
    {
        FPlan *Hub, *Tire, *Brake;
        FWyAxleMeshes Meshes() const
        {
            return {CastChecked<UStaticMesh>(Hub->Object), CastChecked<UStaticMesh>(Tire->Object),
                    Brake ? CastChecked<UStaticMesh>(Brake->Object) : nullptr};
        }
    };
    FAxlePlan Front{}, Rear{};
    UClass *VehicleParent = nullptr;
    if (CreateBlueprints)
    {
        // First creation may be retried. Never modify an existing asset on this path.
        if (ExistingSkeleton || ExistingMesh || Plans.ContainsByPredicate([](const FPlan &P) { return !P.New; }) ||
            FindAsset(V.Blueprint(false)) || FindAsset(V.Blueprint(true)))
            return Error(TEXT("车辆目录已有资产，请重新比对。"));
        TArray<FString> Missing;
        if (!WriteSkeleton) Missing.Add(TEXT("Root"));
        if (!BodyMesh) Missing.Add(TEXT("车身骨骼网格体"));
        auto WheelPlan = [&](EWyWheelPart Part, bool bFront)
        {
            const auto Names = WyWheelMeshNames(Part, bFront);
            FPlan* Plan = MeshPlan(V.StaticMesh(Names.Preferred));
            if (!Plan && Names.Fallback)
                Plan = MeshPlan(V.StaticMesh(Names.Fallback));
            if (!Plan && Part != EWyWheelPart::Brake)
                Missing.Add(FString::Printf(TEXT("LOD0_%s 或 LOD0_%s"), Names.Preferred, Names.Fallback));
            return Plan;
        };
        for (const bool bFront : {true, false})
            (bFront ? Front : Rear) = {WheelPlan(EWyWheelPart::Hub, bFront), WheelPlan(EWyWheelPart::Tire, bFront),
                                       WheelPlan(EWyWheelPart::Brake, bFront)};
        for (const FWyWheelBinding &Wheel : WyVehicleWheels)
            for (const TCHAR *Bone : {Wheel.WheelBone, Wheel.BrakeBone})
                if (Ref.FindBoneIndex(Bone) == INDEX_NONE)
                    Missing.Add(Bone);
        if (!Missing.IsEmpty())
            return Error(TEXT("首次创建车辆蓝图缺少：") + FString::Join(Missing, TEXT("、")));
        VehicleParent = WyResolveVehicleParent(Why);
        if (!VehicleParent || !WyValidateAnimBlueprintDependencies(Why))
            return Error(Why);
    }
    // For new vehicles the complete objects are the undo payload. Start that
    // transaction after both compilers succeed so redo preserves their CDOs and graphs.
    // New instances are restored as complete objects by FCreatedAssetChange.
    // Their initialization must not also serialize their original outer/name in
    // this transaction, or the engine can move them back after creation undo.
    TArray<UObject *> Created;
    Progress.EnterProgressFrame(1.f, LOCTEXT("ApplyMaterials", "准备车辆材质实例"));
    WyCreatePlannedVehicleMaterials(MaterialPlan, Created);
    TOptional<FScopedTransaction> Transaction;
    if (!CreateBlueprints)
        Transaction.Emplace(NSLOCTEXT("WyVehicleAssetBridge", "SyncAssets", "Synchronize vehicle assets"));
    auto Create = [&](const FString &Path, UClass *Class) -> UObject *
    {
        UPackage *Package = CreatePackage(*Path);
        return NewObject<UObject>(Package, Class, FName(*FPackageName::GetLongPackageAssetName(Path)),
                                  RF_Public | RF_Standalone | RF_Transactional);
    };
    USkeleton *Skeleton = ExistingSkeleton ? ExistingSkeleton : (ExistingMesh ? ExistingMesh->GetSkeleton() : nullptr);
    const float WorkPerAsset = 4.f / (Plans.Num() + (WriteSkeleton ? 1 : 0));
    if (WriteSkeleton)
    {
        Progress.EnterProgressFrame(WorkPerAsset, LOCTEXT("WriteSkeleton", "写入车辆骨骼"));
        Skeleton = ExistingSkeleton;
        if (!Skeleton)
        {
            Skeleton = CastChecked<USkeleton>(Create(V.SkeletonPath, USkeleton::StaticClass()));
            Created.Add(Skeleton);
        }
        auto Change =
            MakeUnique<FSkeletonChange>(Skeleton->GetReferenceSkeleton(), Ref, Skeleton->GetOutermost()->IsDirty());
        Change->Apply(Skeleton);
        if (GUndo && !CreateBlueprints)
            GUndo->StoreUndo(Skeleton, MoveTemp(Change));
    }
    for (auto &P : Plans)
    {
        Progress.EnterProgressFrame(WorkPerAsset, FText::Format(LOCTEXT("BuildAsset", "构建 {0}"),
            FText::FromString(FPackageName::GetLongPackageAssetName(P.Path))));
        if (!P.Object)
        {
            UClass *Class =
                P.Kind == TEXT("staticMesh")
                    ? UStaticMesh::StaticClass()
                    : (P.Kind == TEXT("skeletalPart") ? USkeletalMesh::StaticClass() : UPhysicsAsset::StaticClass());
            P.Object = Create(P.Path, Class);
            Created.Add(P.Object);
        }
        if (P.Kind == TEXT("physics"))
        {
            auto *Physics = CastChecked<UPhysicsAsset>(P.Object);
            int32 Index = Physics->FindBodyIndex(TEXT("Body"));
            bool Exists = Physics->SkeletalBodySetups.IsValidIndex(Index);
            FKAggregateGeom Before;
            if (Exists)
                Before = Physics->SkeletalBodySetups[Index]->AggGeom;
            auto Change = MakeUnique<FPhysicsChange>(Before, P.Shapes, Exists, Physics->GetOutermost()->IsDirty());
            Change->Apply(Physics);
            if (GUndo && !CreateBlueprints)
                GUndo->StoreUndo(Physics, MoveTemp(Change));
        }
        else
        {
            for (const auto& Binding : P.PendingMaterials)
            {
                auto* Material = WyPlannedVehicleMaterial(MaterialPlan, Binding.Value);
                if (P.Kind == TEXT("skeletalPart"))
                    P.Mesh.SkeletalMaterials[Binding.Key].MaterialInterface = Material;
                else
                    P.Mesh.StaticMaterials[Binding.Key].MaterialInterface = Material;
            }
            if (P.New || WriteSkeleton)
                P.Mesh.Skeleton = Skeleton;
            auto Change = MakeUnique<FMeshChange>(Capture(P.Object), P.Mesh);
            Change->Apply(P.Object);
            if (GUndo && !CreateBlueprints)
                GUndo->StoreUndo(P.Object, MoveTemp(Change));
        }
        P.Object->MarkPackageDirty();
    }
    Progress.EnterProgressFrame(0.5f, LOCTEXT("LinkPhysics", "关联骨骼网格体与物理资产"));
    if (BodyMesh || BodyPhysics)
    {
        auto *Mesh = BodyMesh ? CastChecked<USkeletalMesh>(BodyMesh->Object) : ExistingMesh;
        auto *Physics = Cast<UPhysicsAsset>(BodyPhysics ? BodyPhysics->Object : FindAsset(V.Physics()));
        LinkVehiclePhysics(Mesh, Physics, Created);
    }
    if (CreateBlueprints)
    {
        const FString AnimPath = V.Blueprint(true), ActorPath = V.Blueprint(false);
        UAnimBlueprint *Animation = nullptr;
        UBlueprint *Actor = nullptr;
        auto *Mesh = CastChecked<USkeletalMesh>(BodyMesh->Object);
        // Factories perform an initial compile internally without a SkipSave option.
        TGuardValue<TEnumAsByte<ESaveOnCompile>> NoAutoSave(GetMutableDefault<UBlueprintEditorSettings>()->SaveOnCompile, SoC_Never);
        Progress.EnterProgressFrame(1.f, LOCTEXT("CreateAnimBlueprint", "创建并编译动画蓝图"));
        bool Ok = WyCreateAnimBlueprint(CreatePackage(*AnimPath), FName(*FPackageName::GetLongPackageAssetName(AnimPath)),
                                        Skeleton, Mesh, Animation, Why);
        if (Ok)
        {
            Progress.EnterProgressFrame(1.f, LOCTEXT("CreateVehicleBlueprint", "创建并编译车辆蓝图"));
            Ok = WyCreateVehicleBlueprint(CreatePackage(*ActorPath), FName(*FPackageName::GetLongPackageAssetName(ActorPath)),
                VehicleParent, Mesh, Animation, Front.Meshes(), Rear.Meshes(), Actor, Why);
        }
        if (Animation) Created.Add(Animation);
        if (Actor) Created.Add(Actor);
        if (!Ok)
        {
            // Only brand-new objects can reach this branch. They have not been published.
            for (int32 Index = Created.Num() - 1; Index >= 0; --Index)
            {
                UObject *Object = Created[Index];
                UPackage *Package = Object->GetOutermost();
                Object->ClearFlags(RF_Public | RF_Standalone);
                const FName TemporaryName = MakeUniqueObjectName(GetTransientPackage(), Object->GetClass(), Object->GetFName());
                Object->Rename(*TemporaryName.ToString(), GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
                Package->SetDirtyFlag(false);
            }
            return Error(Why);
        }
        Transaction.Emplace(NSLOCTEXT("WyVehicleAssetBridge", "CreateVehicle", "Create vehicle assets and blueprints"));
    }
    Progress.EnterProgressFrame(0.5f, LOCTEXT("RegisterAssets", "登记资源与撤销记录"));
    for (auto *O : Created)
        WyRegisterCreatedAsset(O, false);
    auto Result = MakeShared<FJsonObject>();
    Result->SetBoolField(TEXT("ok"), true);
    JArray TouchedPackages;
    for (const FPlan& Plan : Plans)
        TouchedPackages.Add(MakeShared<FJsonValueString>(Plan.Path));
    if (WriteSkeleton)
        TouchedPackages.Add(MakeShared<FJsonValueString>(V.SkeletonPath));
    Result->SetArrayField(TEXT("touchedPackages"), MoveTemp(TouchedPackages));
    Progress.EnterProgressFrame(0.f);
    return Result;
}
} // namespace WyAssets

void WyRegisterCreatedAsset(UObject* Asset, bool bWasPackageDirty)
{
    Asset->MarkPackageDirty();
    FAssetRegistryModule::AssetCreated(Asset);
    if (GUndo)
        GUndo->StoreUndo(Asset, MakeUnique<WyAssets::FCreatedAssetChange>(Asset, bWasPackageDirty));
}

FString WyVehicleRootForFolder(const FString& Folder)
{
    FString Path = Folder;
    if (Path.StartsWith(TEXT("/All/Game/"), ESearchCase::CaseSensitive))
        Path.RightChopInline(4);
    Path.RemoveFromEnd(TEXT("/"));
    if (!Path.StartsWith(TEXT("/Game/Vehicle/"), ESearchCase::CaseSensitive) || !FPackageName::IsValidLongPackageName(Path))
        return {};
    TArray<FString> Segments;
    Path.ParseIntoArray(Segments, TEXT("/"), true);
    if (Segments.Num() < 5)
        return {};
    const FString& VehicleName = Segments[3];
    const FString& VariantFolder = Segments[4];
    if (!VariantFolder.StartsWith(VehicleName + TEXT("_"), ESearchCase::CaseSensitive) || VariantFolder.Len() <= VehicleName.Len() + 1)
        return {};
    return FString(TEXT("/Game/Vehicle")) / Segments[2] / VehicleName / VariantFolder;
}

FWyWheelMeshNames WyWheelMeshNames(EWyWheelPart Part, bool bFront)
{
    switch (Part)
    {
    case EWyWheelPart::Hub: return {bFront ? TEXT("HubF_0000") : TEXT("HubB_0000"), TEXT("Hub_0000")};
    case EWyWheelPart::Tire: return {bFront ? TEXT("TireF_0000") : TEXT("TireB_0000"), TEXT("Tire_0000")};
    case EWyWheelPart::Brake: return {bFront ? TEXT("BrakeF") : TEXT("BrakeR"), bFront ? nullptr : TEXT("BrakeB")};
    }
    return {};
}

UStaticMesh* WyFindWheelPartAsset(const UBlueprint* Blueprint, const USkeletalMesh* BodyMesh,
                                  EWyWheelPart Part, int32 WheelIndex, FText& Reason)
{
    if (!Blueprint || WheelIndex < 0 || WheelIndex >= UE_ARRAY_COUNT(WyVehicleWheels))
        return nullptr;
    const bool bFront = WyVehicleWheels[WheelIndex].bFront;
    const auto Names = WyWheelMeshNames(Part, bFront);
    const TCHAR* PartName = Names.Preferred;
    if (!PartName)
        return nullptr;
    const auto VehicleFolder = [](const UObject* Object)
    {
        return WyVehicleRootForFolder(FPackageName::GetLongPackagePath(Object->GetOutermost()->GetName()));
    };
    WyAssets::FVehicle Vehicle;
    Vehicle.Base = VehicleFolder(Blueprint);
    if (Vehicle.Base.IsEmpty() && BodyMesh)
        Vehicle.Base = VehicleFolder(BodyMesh);
    if (Vehicle.Base.IsEmpty())
    {
        Reason = LOCTEXT("NoWheelVehicleFolder", "无法从当前蓝图或车身骨骼网格确定车辆变体目录。");
        return nullptr;
    }
    auto Match = WyAssets::MatchStaticMesh(Vehicle, PartName, false);
    if (Names.Fallback && !Match.Mesh && !Match.ConflictLods && !Match.bCompiling)
    {
        PartName = Names.Fallback;
        Match = WyAssets::MatchStaticMesh(Vehicle, PartName, false);
    }
    if (Match.ConflictLods || Match.bCompiling)
        Reason = FText::FromString(WyAssets::StaticMeshConflict(PartName));
    else if (!Match.Mesh)
        Reason = FText::Format(LOCTEXT("WheelMeshMissing", "{0} 中缺少静态网格 {1}。"),
            FText::FromString(Vehicle.Base / TEXT("StaticMesh")),
            FText::FromString(Names.Fallback ? FString::Printf(TEXT("SM_%s 或 SM_%s"), Names.Preferred, Names.Fallback)
                                             : FString(TEXT("SM_")) + Names.Preferred));
    return Match.Mesh;
}

TSharedPtr<FJsonObject> WyCollapseHulls(const TSharedPtr<FJsonObject>& Request)
{
    using namespace WyAssets;
    const JArray* Items = nullptr;
    if (!Request->TryGetArrayField(TEXT("items"), Items) || Items->IsEmpty())
        return WyAssets::Error(TEXT("请选择至少一个网格以生成碰撞体。"));

    JArray Results;
    Results.Reserve(Items->Num());
    TSet<FString> Seen, Duplicates;
    for (const auto& Value : *Items)
    {
        const JObject* ItemObject = nullptr;
        FString Id;
        if (Value && Value->TryGetObject(ItemObject) && (*ItemObject)->HasTypedField<EJson::String>(TEXT("id")) &&
            (*ItemObject)->TryGetStringField(TEXT("id"), Id))
        {
            if (Seen.Contains(Id)) Duplicates.Add(Id);
            else Seen.Add(Id);
        }
    }
    for (const auto& Value : *Items)
    {
        FString Id, Name, Why;
        const JObject* Input = nullptr;
        const JArray *Positions = nullptr, *Triangles = nullptr;
        TArray<FVector> Points;
        TArray<FIntVector> Faces;
        JObject Result = MakeShared<FJsonObject>();
        if (Value && Value->TryGetObject(Input))
        {
            if ((*Input)->HasTypedField<EJson::String>(TEXT("id"))) (*Input)->TryGetStringField(TEXT("id"), Id);
            if ((*Input)->HasTypedField<EJson::String>(TEXT("name"))) (*Input)->TryGetStringField(TEXT("name"), Name);
        }
        if (Id.IsEmpty() || Name.IsEmpty())
            Why = TEXT("网格缺少标识或名称。");
        else if (Duplicates.Contains(Id))
            Why = TEXT("请求中有重复的网格标识。");
        else if (!(*Input)->TryGetArrayField(TEXT("positions"), Positions) ||
                 !(*Input)->TryGetArrayField(TEXT("triangles"), Triangles) || Triangles->IsEmpty())
            Why = TEXT("网格缺少顶点或三角面。");
        else if (DecodeConvexSurface(*Positions, *Triangles, FTransform::Identity, Points, Faces, Why, true))
            Result = ConvexSurfaceJson(Name, Points, Faces, FTransform::Identity, FTransform::Identity);
        if (!Why.IsEmpty())
        {
            Result->SetStringField(TEXT("error"), Why);
            Result->SetStringField(TEXT("name"), Name);
        }
        Result->SetStringField(TEXT("id"), Id);
        Results.Add(JV(Result));
    }
    auto Reply = MakeShared<FJsonObject>();
    Reply->SetBoolField(TEXT("ok"), true);
    Reply->SetArrayField(TEXT("items"), MoveTemp(Results));
    return Reply;
}

bool WyVehicleLodStamps(UObject* LoadedAsset, TArray<FString>& OrderedLodIds, FString& SharedSignature)
{
    check(IsInGameThread());
    OrderedLodIds.Reset();
    SharedSignature.Reset();
    auto* Skin = Cast<USkeletalMesh>(LoadedAsset);
    auto* Static = Cast<UStaticMesh>(LoadedAsset);
    if ((!Skin && !Static) || (Skin ? Skin->IsCompiling() : Static->IsCompiling()))
        return false;
    FBufferArchive Common;
    auto String = [&Common](FString Value) { Common << Value; };
    String(LoadedAsset->GetPathName());
    String(WySlotScopesText(LoadedAsset));
    auto AddSlots = [&](const auto& Slots) {
        int32 Count = Slots.Num();
        Common << Count;
        for (const auto& S : Slots)
        {
            String(S.MaterialSlotName.ToString());
            String(S.ImportedMaterialSlotName.ToString());
            String(GetPathNameSafe(S.MaterialInterface));
        }
    };
    if (Skin)
    {
        AddSlots(Skin->GetMaterials());
        String(GetPathNameSafe(Skin->GetSkeleton()));
        String(GetPathNameSafe(Skin->GetPhysicsAsset()));
        const auto& Ref = Skin->GetRefSkeleton();
        for (int32 B = 0; B < Ref.GetRawBoneNum(); ++B)
        {
            String(Ref.GetBoneName(B).ToString());
            int32 Parent = Ref.GetParentIndex(B);
            auto Transform = Ref.GetRawRefBonePose()[B];
            Common << Parent << Transform;
        }
    }
    else
        AddSlots(Static->GetStaticMaterials());
    const int32 Count = Skin ? Skin->GetNumSourceModels() : Static->GetNumSourceModels();
    TArray<FString> Ids;
    for (int32 L = 0; L < Count; ++L)
    {
        const auto* Bulk = Skin ? Skin->GetSourceModel(L).GetMeshDescriptionBulkData()
                                : Static->GetSourceModel(L).GetMeshDescriptionBulkData();
        // This ID is built from the stored source GUID and serialization versions.
        // It does not load, copy, serialize or traverse a MeshDescription.
        if (!Bulk || Bulk->IsEmpty())
            return false;
        auto Id = Bulk->GetUnversionedIdString();
        FBufferArchive Source;
        Source << Id;
        if (Skin)
        {
            const auto* Info = Skin->GetLODInfo(L);
            const auto* Model = Skin->GetImportedModel();
            if (!Info || !Model || !Model->LODModels.IsValidIndex(L))
                return false;
            for (int32 Slot : Info->LODMaterialMap)
                Source << Slot;
            const auto& Sections = Model->LODModels[L].Sections;
            TMap<int32, int32> Seen;
            for (int32 I = 0; I < Sections.Num(); ++I)
            {
                const auto& Section = Sections[I];
                int32 Slot = Section.MaterialIndex;
                uint32 Index = Section.BaseIndex, Faces = Section.NumTriangles;
                Source << Slot << Index << Faces;
                const int32 Target =
                    Info->LODMaterialMap.IsValidIndex(I) && Skin->GetMaterials().IsValidIndex(Info->LODMaterialMap[I])
                        ? Info->LODMaterialMap[I]
                        : Slot;
                // Different overrides on chunks of the same material depend on the
                // render/import vertex map. A cheap stamp cannot prove equivalence.
                if (const int32* Other = Seen.Find(Slot); Other && *Other != Target)
                    return false;
                Seen.Add(Slot, Target);
            }
        }
        else
        {
            const auto& Map = Static->GetSectionInfoMap();
            // Map keys can be sparse after manual section edits.
            TArray<uint32> Keys;
            for (const auto& Pair : Map.Map)
                if ((Pair.Key >> 16) == uint32(L))
                    Keys.Add(Pair.Key);
            Keys.Sort();
            for (uint32 Key : Keys)
            {
                int32 Mat = Map.Map.FindChecked(Key).MaterialIndex;
                Source << Key << Mat;
            }
        }
        Ids.Add(FMD5::HashBytes(Source.GetData(), Source.Num()));
    }
    SharedSignature = FMD5::HashBytes(Common.GetData(), Common.Num());
    OrderedLodIds = MoveTemp(Ids);
    return true;
}

TUniquePtr<IWyVehicleReadJob> WyBeginVehicleRead(const TSharedPtr<FJsonObject>& Request, const FWyAssetReadScope& Scope)
{
    check(IsInGameThread());
    return MakeUnique<WyAssets::FVehicleReadJob>(Request, Scope);
}

TSharedPtr<FJsonObject> WyReadVehicleItems(const TSharedPtr<FJsonObject>& Request, const FWyAssetReadScope& Scope)
{
    check(IsInGameThread());
    WyAssets::FVehicleReadJob Read(Request, Scope);
    FScopedSlowTask Progress(FMath::Max(1, Read.AssetCount()), LOCTEXT("ReadAssets", "读取车辆资源"));
    Progress.Visibility = ESlowTaskVisibility::ForceVisible;
    Read.ReportTo(Progress);
    Read.Step(DBL_MAX);
    return Read.GetResult();
}

TSharedPtr<FJsonObject> WyHandleAssets(const TSharedPtr<FJsonObject> &Request)
{
    if (!IsInGameThread())
        return WyAssets::Error(TEXT("Asset operations require the editor game thread"));
    FString Op;
    if (!Request || !Request->TryGetStringField(TEXT("op"), Op))
        return WyAssets::Error(TEXT("Missing operation"));
    if (Op == TEXT("hulls"))
        return WyBuildVehicleHulls(Request);
    WyAssets::FVehicle Vehicle;
    if (!WyAssets::Vehicle(Request, Vehicle))
        return WyAssets::Error(TEXT("Invalid vehicle type/name/variant"));
    if (Op == TEXT("read"))
    {
        FWyAssetReadScope Full;
        Full.bFullVehicle = true;
        return WyReadVehicleItems(Request, Full);
    }
    Vehicle.SkeletonPath = WyAssets::ResolveSkeletonPath(Vehicle);
    if (Op == TEXT("write"))
        return WyAssets::Write(Request, Vehicle);
    return WyAssets::Error(TEXT("Unknown asset operation"));
}

#undef LOCTEXT_NAMESPACE
