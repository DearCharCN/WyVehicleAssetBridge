#include "BridgeItemCache.h"
#include "BridgeAssets.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/Async.h"
#include "Editor.h"
#include "Subsystems/ImportSubsystem.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Animation/Skeleton.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/PackageReload.h"
#include "UObject/UnrealType.h"

namespace
{
using FObject = TSharedPtr<FJsonObject>;
using FItems = TArray<TSharedPtr<FJsonValue>>;
const FWyCacheWriteScope* ActiveWrite = nullptr;
TArray<TFuture<FItems>> RetiredWorkers;

// A typed, length-prefixed stream avoids formatting every float as text. All snapshots are hashed on
// this host, using the same encoding for optimistic writes, polling and a newly connected peer.
class FItemDigest
{
    FMD5 Hash;
    uint8 Buffer[8192];
    int32 Size = 0;
    int32 Visits = 0;
    TAtomic<bool>* Stop;
    void Bytes(const void* Data, int32 Length)
    {
        const auto* Source = static_cast<const uint8*>(Data);
        while (Length > 0)
        {
            const int32 N = FMath::Min(int32(sizeof(Buffer)) - Size, Length);
            FMemory::Memcpy(Buffer + Size, Source, N);
            Source += N;
            Length -= N;
            Size += N;
            if (Size == sizeof(Buffer)) { Hash.Update(Buffer, Size); Size = 0; }
        }
    }
    void Count(int32 N) { Bytes(&N, sizeof(N)); }
    void Text(FStringView S)
    {
        FTCHARToUTF8 UTF8(S.GetData(), S.Len());
        Count(UTF8.Length());
        Bytes(UTF8.Get(), UTF8.Length());
    }
    bool Value(const TSharedPtr<FJsonValue>& V)
    {
        if ((++Visits & 1023) == 0 && Stop && Stop->Load()) return false;
        uint8 Type = uint8(V->Type);
        Bytes(&Type, 1);
        switch (V->Type)
        {
        case EJson::Object: return Object(V->AsObject());
        case EJson::Array:
            Count(V->AsArray().Num());
            for (const auto& Element : V->AsArray()) if (!Value(Element)) return false;
            break;
        case EJson::String: Text(V->AsString()); break;
        case EJson::Number: { const double D = V->AsNumber(); Bytes(&D, sizeof(D)); break; }
        case EJson::Boolean: { const uint8 B = V->AsBool() ? 1 : 0; Bytes(&B, 1); break; }
        default: break;
        }
        return true;
    }
    bool Object(const FObject& O)
    {
        using FField = TPair<FStringView, const TSharedPtr<FJsonValue>*>;
        TArray<FField, TInlineAllocator<12>> Fields;
        for (const auto& P : O->Values)
            Fields.Emplace(FStringView(*P.Key, P.Key.Len()), &P.Value);
        Fields.Sort([](const FField& A, const FField& B)
        {
            return A.Key.Compare(B.Key, ESearchCase::CaseSensitive) < 0;
        });
        Count(Fields.Num());
        for (const auto& Field : Fields)
        {
            Text(Field.Key);
            if (!Value(*Field.Value)) return false;
        }
        return true;
    }
public:
    explicit FItemDigest(TAtomic<bool>* InStop) : Stop(InStop) {}
    FString Run(const FObject& O)
    {
        if (!Object(O) || (Stop && Stop->Load())) return {};
        Hash.Update(Buffer, Size);
        uint8 Digest[16];
        Hash.Final(Digest);
        return BytesToHex(Digest, sizeof(Digest));
    }
};

struct FSourceStamp
{
    TArray<FString> Lods;
    FString Shared;
    bool bValid = false;
};

struct FDirty
{
    bool bPending = false;
    bool bUnknown = false;
    bool bWhole = false;
    TSet<FString> KnownIds;
    // LOD is a hint only for a source-geometry property, never for a shared property.
    TSet<int32> LodHints;
};

struct FPackageWatch
{
    uint64 Generation = 0;
    FDirty Dirty;
    FSourceStamp Stamp;
    double Due = 0.;
};

struct FEntry
{
    FString Package;
    FString Revision;
    int32 Lod = 0;
};

// One small identity table per vehicle, independent of the lifetime of acknowledged geometry.
struct FHullVersions
{
    TArray<FString> Order;
    TMap<FString, FString> ByName;
    bool bCertain = true;

    explicit FHullVersions(const FObject& Item = {})
    {
        if (!Item) return;
        const FObject* Versions;
        if (!Item->TryGetStringArrayField(TEXT("hullOrder"), Order) ||
            !Item->TryGetObjectField(TEXT("hullRevisions"), Versions))
        {
            bCertain = false;
            return;
        }
        for (const auto& P : (*Versions)->Values) ByName.Add(FString(P.Key), P.Value->AsString());
    }

    FString Revision(TAtomic<bool>* Stop = nullptr) const
    {
        auto Descriptor = MakeShared<FJsonObject>();
        FItems Ordered;
        for (const FString& Name : Order)
        {
            Ordered.Add(MakeShared<FJsonValueString>(Name));
            Ordered.Add(MakeShared<FJsonValueString>(ByName.FindChecked(Name)));
        }
        Descriptor->SetArrayField(TEXT("orderedNamedConvexes"), MoveTemp(Ordered));
        return FItemDigest(Stop).Run(Descriptor);
    }

    FObject ChangesFrom(const FHullVersions& Previous) const
    {
        auto Info = MakeShared<FJsonObject>();
        Info->SetBoolField(TEXT("identityUncertain"), !bCertain || !Previous.bCertain);
        if (bCertain && Previous.bCertain)
        {
            FItems Changed, Removed;
            for (const FString& Name : Order)
            {
                const FString* OldRevision = Previous.ByName.Find(Name);
                if (!OldRevision || *OldRevision != ByName.FindChecked(Name))
                    Changed.Add(MakeShared<FJsonValueString>(Name));
            }
            for (const FString& OldName : Previous.Order)
                if (!ByName.Contains(OldName)) Removed.Add(MakeShared<FJsonValueString>(OldName));
            Info->SetArrayField(TEXT("changed"), MoveTemp(Changed));
            Info->SetArrayField(TEXT("removed"), MoveTemp(Removed));
            Info->SetBoolField(TEXT("orderChanged"), Order != Previous.Order);
        }
        return Info;
    }
};

struct FDelta
{
    uint64 Sequence;
    FObject Item; // Null denotes removal. Geometry can be released once this peer acknowledges it.
    TOptional<FHullVersions> HullBaseline;
};

FString PartOf(const FString& Id, int32& Lod)
{
    int32 End = INDEX_NONE;
    if (!Id.StartsWith(TEXT("LOD")) || !Id.FindChar(TEXT('_'), End) || End <= 3 ||
        !LexTryParseString(Lod, *Id.Mid(3, End - 3)))
        return {};
    return Id.Mid(End + 1);
}

FSourceStamp SampleStamp(UObject* Asset)
{
    FSourceStamp Stamp;
    if (Asset)
        Stamp.bValid = WyVehicleLodStamps(Asset, Stamp.Lods, Stamp.Shared);
    return Stamp;
}

UObject* LoadedAsset(const FString& Package)
{
    const FString Name = FPackageName::GetLongPackageAssetName(Package);
    return FindObject<UObject>(nullptr, *(Package + TEXT(".") + Name));
}
FString HullRevision(const FObject& Shape, const TSharedPtr<FJsonValue>& Source, TAtomic<bool>* Stop)
{
    if (!Source) return FItemDigest(Stop).Run(Shape);
    auto Combined = MakeShared<FJsonObject>();
    Combined->SetObjectField(TEXT("shape"), Shape);
    Combined->SetField(TEXT("source"), Source);
    return FItemDigest(Stop).Run(Combined);
}

FString StampItem(const FObject& Item, TAtomic<bool>* Stop)
{
    // Omit transport metadata when stamping an already stamped snapshot.
    Item->RemoveField(TEXT("revision"));
    Item->RemoveField(TEXT("hullOrder"));
    Item->RemoveField(TEXT("hullRevisions"));
    Item->RemoveField(TEXT("hullIdentityUncertain"));
    const FString Id = Item->GetStringField(TEXT("id"));
    const FObject* Data = nullptr;
    Item->TryGetObjectField(TEXT("data"), Data);
    if (WyIsHullId(Id) && Data)
        if (const auto* Source = Item->Values.Find(TEXT("hullSourceRevision")))
            return HullRevision(*Data, *Source, Stop);
    const FItems* Shapes;
    if (Id != TEXT("BodyCollider") || !Data || !(*Data)->TryGetArrayField(TEXT("shapes"), Shapes))
        return FItemDigest(Stop).Run(Item);
    auto Digests = MakeShared<FJsonObject>();
    FItems Order;
    TSet<FName> Unique;
    const FItems* Source = nullptr;
    Item->TryGetArrayField(TEXT("hullSourceRevisions"), Source);
    for (int32 I = 0; I < Shapes->Num(); ++I)
    {
        const auto& ShapeValue = (*Shapes)[I];
        const FObject* Shape;
        FString Name;
        if (!ShapeValue->TryGetObject(Shape) || !(*Shape)->TryGetStringField(TEXT("name"), Name) ||
            FName(*Name).IsNone() || Unique.Contains(FName(*Name)))
        {
            Item->SetBoolField(TEXT("hullIdentityUncertain"), true);
            return FItemDigest(Stop).Run(Item);
        }
        Unique.Add(FName(*Name));
        Order.Add(MakeShared<FJsonValueString>(Name));
        const FString ShapeRevision = HullRevision(*Shape, Source && Source->Num() == Shapes->Num() ? (*Source)[I] : nullptr, Stop);
        if (ShapeRevision.IsEmpty()) return {};
        Digests->SetStringField(Name, ShapeRevision);
    }
    Item->SetArrayField(TEXT("hullOrder"), MoveTemp(Order));
    Item->SetObjectField(TEXT("hullRevisions"), Digests);
    return FHullVersions(Item).Revision(Stop);
}
}

FString FWyItemCache::CalculateRevision(const FObject& Item) { return StampItem(Item, nullptr); }
void FWyItemCache::FinishBackgroundWork()
{
    for (auto& Worker : RetiredWorkers) Worker.Wait();
    RetiredWorkers.Reset();
}

struct FWyItemCache::FImpl
{
    // Only used synchronously on the editor thread, e.g. for bridge-authored writes.
    static TArray<FImpl*> Observers;
    FString Path, VehicleName, Epoch;
    FObject Request;
    TMap<FString, FEntry> Entries;
    FHullVersions Hulls;
    // Only retains small name/revision tables for cursors actually sent to this peer.
    TMap<uint64, FHullVersions> DeliveredHulls;
    TMap<FString, FDelta> Changes;
    TMap<FString, FPackageWatch> Watches;
    TArray<TWeakObjectPtr<UObject>> BoundObjects;
    TWeakObjectPtr<UImportSubsystem> Importer;
    uint64 Sequence = 0, Acknowledged = 0;
    bool bReset = false;
    TAtomic<bool> bRescan{false};
    double NextSample = 0.;
    FString CurrentPackage;
    uint64 CurrentGeneration = 0;
    uint64 SamplingSteps = 0;
    uint64 SupersededJobs = 0;
    TArray<FWyAssetReadScope> Scopes;
    int32 ScopeIndex = 0;
    FSourceStamp CurrentStamp;
    TUniquePtr<IWyVehicleReadJob> Job;
    TFuture<FItems> Worker;
    TSharedPtr<TAtomic<bool>> Cancel;
    bool Bound = false;

    FString Skeletal() const { return Path / TEXT("SkeletalMesh") / (TEXT("SK_") + VehicleName); }
    FString Physics() const { return Path / TEXT("PhysicsAsset") / (TEXT("PHYS_") + VehicleName + TEXT("_Body")); }
    // These are logical watch keys. Skeleton lookup can choose a legacy package.
    FString Skeleton() const { return Path / TEXT("Skeleton"); }
    FString PackageFor(const FString& Id, const FObject& Item = {}) const
    {
        if (Id == TEXT("Root")) return Skeleton();
        if (Id == TEXT("BodyCollider") || WyIsHullId(Id)) return Physics();
        int32 Lod = 0;
        const FString Part = PartOf(Id, Lod);
        if (Part.IsEmpty()) return {};
        FString Kind;
        if (Item) Item->TryGetStringField(TEXT("kind"), Kind);
        if (Kind == TEXT("staticMesh") || Part.StartsWith(TEXT("Hub_")) || Part.StartsWith(TEXT("Tire_")) ||
            Part == TEXT("BrakeF") || Part == TEXT("BrakeB") || Part == TEXT("BrakeR"))
            return Path / TEXT("StaticMesh") / (TEXT("SM_") + Part);
        return Skeletal();
    }

    FString KeyForPackage(const FString& Package) const
    {
        if (Package == Skeletal() || Package == Physics()) return Package;
        const FString Folder = FPackageName::GetLongPackagePath(Package);
        if (Folder == Skeleton()) return Skeleton();
        if (Folder == Path / TEXT("StaticMesh"))
            return Folder / (TEXT("SM_") + WyStaticMeshPartName(FPackageName::GetLongPackageAssetName(Package)));
        return {};
    }

    UObject* FindMesh(const FString& Key) const
    {
        if (Key == Skeleton() || Key == Physics()) return nullptr;
        if (UObject* Asset = LoadedAsset(Key)) return Asset;
        if (FPackageName::GetLongPackagePath(Key) == Path / TEXT("StaticMesh"))
            return LoadedAsset(FPackageName::GetLongPackagePath(Key) /
                               WyStaticMeshPartName(FPackageName::GetLongPackageAssetName(Key)));
        return nullptr;
    }

    void Mark(const FString& Key, const TSet<FString>* Known = nullptr, bool Whole = false, int32 Lod = INDEX_NONE)
    {
        if (Key.IsEmpty()) return;
        auto& Watch = Watches.FindOrAdd(Key);
        if (Key == CurrentPackage && Watch.Generation == CurrentGeneration && (Job || Worker.IsValid()))
            ++SupersededJobs;
        ++Watch.Generation;
        Watch.Due = FPlatformTime::Seconds() + 0.12;
        Watch.Dirty.bPending = true;
        Watch.Dirty.bWhole |= Whole;
        if (Known) Watch.Dirty.KnownIds.Append(*Known);
        else if (Lod != INDEX_NONE) Watch.Dirty.LodHints.Add(Lod);
        else Watch.Dirty.bUnknown = true;
        if (Key == CurrentPackage && Cancel) Cancel->Store(true);
    }

    void Notice(const FString& Package, bool Whole = false, int32 Lod = INDEX_NONE)
    {
        const FString Key = KeyForPackage(Package);
        if (Key.IsEmpty()) return;
        TSet<FString> Known;
        if (ActiveWrite && ActiveWrite->Path == Path)
            for (const FString& Id : ActiveWrite->ItemIds)
                if (PackageFor(Id) == Key) Known.Add(Id);
        Mark(Key, Known.IsEmpty() ? nullptr : &Known, Whole && Known.IsEmpty(), Lod);
        // The BodyCollider mesh is expressed in the reference pose of the vehicle.
        if (Key == Skeleton()) Mark(Physics(), nullptr, true);
    }

    void ObjectEvent(UObject* Object)
    {
        if (!IsInGameThread()) { bRescan.Store(true); return; }
        if (Object && !Path.IsEmpty() && Object->GetOutermost() != GetTransientPackage())
            Notice(Object->GetOutermost()->GetName());
    }
    void PropertyEvent(UObject* Object, FPropertyChangedEvent& Event)
    {
        if (!IsInGameThread()) { bRescan.Store(true); return; }
        if (!Object || Path.IsEmpty()) return;
        const FName Name = Event.GetMemberPropertyName();
        const bool bLodProperty = Name == TEXT("SourceModels") || Name == TEXT("LODInfo");
        const int32 Lod = bLodProperty ? Event.GetArrayIndex(Name.ToString()) : INDEX_NONE;
        Notice(Object->GetOutermost()->GetName(), !bLodProperty, Lod);
    }
    void Transaction(UObject* Object, const FTransactionObjectEvent&) { ObjectEvent(Object); }
    void Imported(UFactory*, UObject* Asset) { ObjectEvent(Asset); }
    void LodImported(UObject* Asset, int32 Lod)
    {
        if (!IsInGameThread()) { bRescan.Store(true); return; }
        if (Asset) Notice(Asset->GetOutermost()->GetName(), false, Lod);
    }
    void PhysicsEvent(const UPhysicsAsset* Asset) { ObjectEvent(const_cast<UPhysicsAsset*>(Asset)); }
    void RegistryEvent(const FAssetData& Asset) { Lifecycle(Asset.PackageName.ToString()); }
    void RenameEvent(const FAssetData& Asset, const FString& Previous)
    {
        Lifecycle(FPackageName::ObjectPathToPackageName(Previous));
        RegistryEvent(Asset);
    }
    void Lifecycle(const FString& Package)
    {
        if (!IsInGameThread()) { bRescan.Store(true); return; }
        if (Path.IsEmpty() || !Package.StartsWith(Path + TEXT("/"))) return;
        Notice(Package, true);
        if (Package.StartsWith(Path / TEXT("MaterialInstance/")))
            for (const auto& Pair : Watches)
                if (Pair.Key == Skeletal() || Pair.Key.StartsWith(Path / TEXT("StaticMesh/")))
                    Mark(Pair.Key, nullptr, true);
    }
    void Replaced(const FCoreUObjectDelegates::FReplacementObjectMap& Pairs)
    {
        if (!IsInGameThread()) { bRescan.Store(true); return; }
        for (const auto& P : Pairs) { ObjectEvent(P.Key); ObjectEvent(P.Value); }
    }
    void Reload(EPackageReloadPhase Phase, FPackageReloadedEvent* Event)
    {
        if (!IsInGameThread()) { bRescan.Store(true); return; }
        if (Phase == EPackageReloadPhase::PostPackageFixup && Event && Event->GetNewPackage())
            Lifecycle(Event->GetNewPackage()->GetName());
    }
    void BindMesh(UObject* Object)
    {
        if (!Object || BoundObjects.Contains(Object)) return;
        if (auto* Mesh = Cast<UStaticMesh>(Object))
        {
            Mesh->GetOnMeshChanged().AddRaw(this, &FImpl::ObjectEvent, static_cast<UObject*>(Mesh));
            Mesh->OnPostMeshBuild().AddRaw(this, &FImpl::MeshBuilt<UStaticMesh>);
        }
        else if (auto* Skel = Cast<USkeletalMesh>(Object))
        {
            Skel->GetOnMeshChanged().AddRaw(this, &FImpl::ObjectEvent, static_cast<UObject*>(Skel));
            Skel->OnPostMeshCached().AddRaw(this, &FImpl::MeshBuilt<USkeletalMesh>);
        }
        else if (auto* SkeletonAsset = Cast<USkeleton>(Object))
            SkeletonAsset->RegisterOnSkeletonHierarchyChanged(USkeleton::FOnSkeletonHierarchyChanged::CreateRaw(
                this, &FImpl::ObjectEvent, static_cast<UObject*>(SkeletonAsset)));
        else return;
        BoundObjects.Add(Object);
    }
    template<class T> void MeshBuilt(T* Mesh) { ObjectEvent(Mesh); }

    void Bind()
    {
        FCoreUObjectDelegates::OnObjectModified.AddRaw(this, &FImpl::ObjectEvent);
        FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &FImpl::PropertyEvent);
        FCoreUObjectDelegates::OnObjectTransacted.AddRaw(this, &FImpl::Transaction);
        FCoreUObjectDelegates::OnObjectsReplaced.AddRaw(this, &FImpl::Replaced);
        FCoreUObjectDelegates::OnObjectsReinstanced.AddRaw(this, &FImpl::Replaced);
        FCoreUObjectDelegates::OnPackageReloaded.AddRaw(this, &FImpl::Reload);
        UPhysicsAsset::OnRefreshPhysicsAssetChange.AddRaw(this, &FImpl::PhysicsEvent);
        auto& Registry = FAssetRegistryModule::GetRegistry();
        Registry.OnAssetAdded().AddRaw(this, &FImpl::RegistryEvent);
        Registry.OnAssetRemoved().AddRaw(this, &FImpl::RegistryEvent);
        Registry.OnAssetRenamed().AddRaw(this, &FImpl::RenameEvent);
        Registry.OnInMemoryAssetCreated().AddRaw(this, &FImpl::ObjectEvent);
        Registry.OnInMemoryAssetDeleted().AddRaw(this, &FImpl::ObjectEvent);
        if (GEditor) Importer = GEditor->GetEditorSubsystem<UImportSubsystem>();
        if (auto* I = Importer.Get())
        {
            I->OnAssetPostImport.AddRaw(this, &FImpl::Imported);
            I->OnAssetReimport.AddRaw(this, &FImpl::ObjectEvent);
            I->OnAssetPostLODImport.AddRaw(this, &FImpl::LodImported);
        }
        Observers.Add(this);
        Bound = true;
    }
    ~FImpl()
    {
        if (Bound)
        {
            Observers.Remove(this);
            FCoreUObjectDelegates::OnObjectModified.RemoveAll(this);
            FCoreUObjectDelegates::OnObjectPropertyChanged.RemoveAll(this);
            FCoreUObjectDelegates::OnObjectTransacted.RemoveAll(this);
            FCoreUObjectDelegates::OnObjectsReplaced.RemoveAll(this);
            FCoreUObjectDelegates::OnObjectsReinstanced.RemoveAll(this);
            FCoreUObjectDelegates::OnPackageReloaded.RemoveAll(this);
            UPhysicsAsset::OnRefreshPhysicsAssetChange.RemoveAll(this);
            if (auto* Registry = IAssetRegistry::Get())
            {
                Registry->OnAssetAdded().RemoveAll(this);
                Registry->OnAssetRemoved().RemoveAll(this);
                Registry->OnAssetRenamed().RemoveAll(this);
                Registry->OnInMemoryAssetCreated().RemoveAll(this);
                Registry->OnInMemoryAssetDeleted().RemoveAll(this);
            }
            if (auto* I = Importer.Get())
            {
                I->OnAssetPostImport.RemoveAll(this);
                I->OnAssetReimport.RemoveAll(this);
                I->OnAssetPostLODImport.RemoveAll(this);
            }
        }
        for (const auto& Weak : BoundObjects)
        {
            if (auto* Mesh = Cast<UStaticMesh>(Weak.Get()))
            {
                Mesh->GetOnMeshChanged().RemoveAll(this);
                Mesh->OnPostMeshBuild().RemoveAll(this);
            }
            else if (auto* Skel = Cast<USkeletalMesh>(Weak.Get()))
            {
                Skel->GetOnMeshChanged().RemoveAll(this);
                Skel->OnPostMeshCached().RemoveAll(this);
            }
            else if (auto* SkeletonAsset = Cast<USkeleton>(Weak.Get()))
                SkeletonAsset->UnregisterOnSkeletonHierarchyChanged(this);
        }
        if (Cancel) Cancel->Store(true);
        if (Worker.IsValid()) RetiredWorkers.Add(MoveTemp(Worker));
        RetiredWorkers.RemoveAll([](const auto& Future) { return Future.IsReady(); });
    }

    void Update(const FString& Id, const FObject& Item, bool bSeed = false)
    {
        const FEntry* Previous = Entries.Find(Id);
        if (Item)
        {
            const FString Revision = Item->GetStringField(TEXT("revision"));
            if (Previous && Previous->Revision == Revision) return;
            int32 Lod = 0;
            PartOf(Id, Lod);
            const FString Package = PackageFor(Id, Item);
            Watches.FindOrAdd(Package);
            Entries.Add(Id, FEntry{Package, Revision, Lod});
            if (Id == TEXT("Root"))
            {
                FString Asset;
                if (Item->TryGetStringField(TEXT("asset"), Asset)) BindMesh(LoadedAsset(Asset));
            }
        }
        else if (!Entries.Remove(Id)) return;
        TOptional<FHullVersions> HullBaseline;
        if (Id == TEXT("BodyCollider"))
        {
            const auto* Outstanding = Changes.Find(Id);
            HullBaseline = Outstanding ? Outstanding->HullBaseline : TOptional<FHullVersions>(MoveTemp(Hulls));
            Hulls = FHullVersions(Item);
        }
        if (!bSeed)
        {
            Changes.Add(Id, FDelta{++Sequence, Item, MoveTemp(HullBaseline)});
            if (Changes.Num() > 2048) { Changes.Empty(); bReset = true; }
        }
    }

    void Apply(const TSet<FString>& Candidates, const FItems& Items)
    {
        TSet<FString> Missing = Candidates;
        for (const auto& V : Items)
        {
            const FObject& Item = V->AsObject();
            const FString Id = Item->GetStringField(TEXT("id"));
            Missing.Remove(Id);
            Update(Id, Item);
        }
        for (const FString& Id : Missing) Update(Id, nullptr);
    }
    TSet<FString> PriorIds(const FWyAssetReadScope& S) const
    {
        if (!S.ItemIds.IsEmpty()) return S.ItemIds;
        TSet<FString> Prior;
        for (const auto& P : Entries)
            if (P.Value.Package == CurrentPackage && (!S.Lod || P.Value.Lod == S.Lod.GetValue()))
                Prior.Add(P.Key);
        return Prior;
    }
    void WholeScope(const FString& Key)
    {
        auto& Scope = Scopes.AddDefaulted_GetRef();
        if (Key == Skeleton()) Scope.ItemIds.Add(TEXT("Root"));
        else if (Key == Physics()) Scope.ItemIds.Add(TEXT("BodyCollider"));
        else Scope.Package = Key;
    }
    void StartPackage(const FString& Key)
    {
        // Object access and read jobs stay on the game thread; the worker will only see detached JSON.
        auto& Watch = Watches.FindChecked(Key);
        CurrentPackage = Key;
        CurrentGeneration = Watch.Generation;
        UObject* Asset = FindMesh(Key);
        BindMesh(Asset);
        CurrentStamp = SampleStamp(Asset);
        ScopeIndex = 0;
        Scopes.Reset();
        const FDirty& Dirty = Watch.Dirty;
        bool Whole = Dirty.bWhole || !CurrentStamp.bValid || !Watch.Stamp.bValid ||
                     CurrentStamp.Shared != Watch.Stamp.Shared;
        if (Key == Skeletal() && CurrentStamp.bValid && Watch.Stamp.bValid && CurrentStamp.Shared != Watch.Stamp.Shared)
        {
            // A new skeleton binding or physics asset can change the other two scopes.
            Mark(Skeleton(), nullptr, true);
            Mark(Physics(), nullptr, true);
        }
        if (Whole)
        {
            WholeScope(Key);
            return;
        }
        TSet<int32> ChangedLods = Dirty.LodHints;
        // A known bridge edit deliberately changes the bulk ID. With verified identical shared
        // settings only its known part should be read; unrelated changed LODs must still be checked.
        TSet<int32> KnownLods;
        for (const FString& Id : Dirty.KnownIds)
        {
            int32 Lod = 0;
            if (!PartOf(Id, Lod).IsEmpty()) KnownLods.Add(Lod);
        }
        const int32 Count = FMath::Max(CurrentStamp.Lods.Num(), Watch.Stamp.Lods.Num());
        for (int32 I = 0; I < Count; ++I)
            if (!CurrentStamp.Lods.IsValidIndex(I) || !Watch.Stamp.Lods.IsValidIndex(I) ||
                CurrentStamp.Lods[I] != Watch.Stamp.Lods[I])
            {
                if (Dirty.bUnknown || !KnownLods.Contains(I) || !CurrentStamp.Lods.IsValidIndex(I) ||
                    !Watch.Stamp.Lods.IsValidIndex(I))
                    ChangedLods.Add(I);
            }
        if (Dirty.bUnknown && ChangedLods.IsEmpty())
        {
            // The live edit did not prove which source LOD changed (e.g. no committed bulk ID).
            WholeScope(Key);
            return;
        }
        for (const int32 Lod : ChangedLods)
        {
            auto& Scope = Scopes.AddDefaulted_GetRef();
            Scope.Package = Key;
            Scope.Lod = Lod;
        }
        if (!Dirty.KnownIds.IsEmpty())
        {
            FWyAssetReadScope Remaining;
            for (const FString& Id : Dirty.KnownIds)
            {
                int32 Lod = 0;
                PartOf(Id, Lod);
                if (!ChangedLods.Contains(Lod)) Remaining.ItemIds.Add(Id);
            }
            if (!Remaining.ItemIds.IsEmpty()) Scopes.Add(MoveTemp(Remaining));
        }
    }

    void SampleLoaded(bool bCheckAll)
    {
        const double Now = FPlatformTime::Seconds();
        if (!bCheckAll && Now < NextSample) return;
        NextSample = Now + 1.;
        if (bCheckAll)
        {
            // Registry delegates may run off-thread; rebuild the list on the editor thread.
            TArray<FAssetData> Assets;
            FAssetRegistryModule::GetRegistry().GetAssetsByPath(FName(*(Path / TEXT("StaticMesh"))), Assets, false);
            for (const auto& Asset : Assets) Watches.FindOrAdd(KeyForPackage(Asset.PackageName.ToString()));
        }
        TArray<FString> Keys;
        Watches.GetKeys(Keys);
        for (const FString& Key : Keys)
        {
            auto& Watch = Watches.FindChecked(Key);
            if (bCheckAll) { Mark(Key, nullptr, true); continue; }
            if (Watch.Dirty.bPending || Key == CurrentPackage) continue;
            UObject* Asset = FindMesh(Key);
            if (!Asset) continue;
            BindMesh(Asset);
            const auto Sample = SampleStamp(Asset);
            if (Sample.bValid && Watch.Stamp.bValid &&
                (Sample.Lods != Watch.Stamp.Lods || Sample.Shared != Watch.Stamp.Shared))
                Mark(Key);
        }
    }

    void AbandonJob()
    {
        CurrentPackage.Reset();
        Job.Reset();
        Scopes.Reset();
        Cancel.Reset();
    }
    void Advance(double Deadline)
    {
        if (Path.IsEmpty() || bReset) return;
        SampleLoaded(bRescan.Exchange(false));
        if (Worker.IsValid())
        {
            if (!Worker.IsReady()) return;
            auto Items = Worker.Consume();
            if (!Cancel->Load() && Watches.FindChecked(CurrentPackage).Generation == CurrentGeneration)
            {
                Apply(PriorIds(Scopes[ScopeIndex]), Items);
                ++ScopeIndex;
            }
        }
        if (!CurrentPackage.IsEmpty() && Watches.FindChecked(CurrentPackage).Generation != CurrentGeneration)
            AbandonJob();
        if (!CurrentPackage.IsEmpty() && ScopeIndex >= Scopes.Num())
        {
            auto& Watch = Watches.FindChecked(CurrentPackage);
            Watch.Stamp = MoveTemp(CurrentStamp);
            Watch.Dirty = {};
            AbandonJob();
        }
        if (CurrentPackage.IsEmpty())
        {
            const double Now = FPlatformTime::Seconds();
            FString Key;
            for (const auto& P : Watches)
                if (P.Value.Dirty.bPending && P.Value.Due <= Now) { Key = P.Key; break; }
            if (Key.IsEmpty()) return;
            StartPackage(Key);
        }
        if (ScopeIndex >= Scopes.Num() || FPlatformTime::Seconds() >= Deadline) return;
        if (!Job) Job = WyBeginVehicleRead(Request, Scopes[ScopeIndex]);
        ++SamplingSteps;
        if (!Job || !Job->Step(Deadline)) return;
        const FObject Result = Job->GetResult();
        Job.Reset();
        const FItems* Items = nullptr;
        if (!Result || !Result->TryGetArrayField(TEXT("items"), Items))
        {
            bool bRetry = false;
            if (Result && Result->TryGetBoolField(TEXT("retry"), bRetry) && bRetry)
            {
                Mark(CurrentPackage, nullptr, true);
                AbandonJob();
                return;
            }
            // A failed discovery must not be interpreted as every item being removed.
            bReset = true;
            return;
        }
        Cancel = MakeShared<TAtomic<bool>>(false);
        Worker = Async(EAsyncExecution::ThreadPool, [Owned = *Items, Stop = Cancel]() mutable
        {
            for (const auto& V : Owned)
            {
                if (Stop->Load()) break;
                const auto& Item = V->AsObject();
                Item->SetStringField(TEXT("revision"), StampItem(Item, Stop.Get()));
            }
            // Never publish partially hashed scopes, including when the last item went stale.
            if (Stop->Load()) Owned.Reset();
            return MoveTemp(Owned);
        });
    }
};

TArray<FWyItemCache::FImpl*> FWyItemCache::FImpl::Observers;

FWyItemCache::FWyItemCache() : Impl(MakeUnique<FImpl>()) {}
FWyItemCache::~FWyItemCache() = default;

void FWyItemCache::Seed(const FObject& Vehicle, const FString& VehiclePath, const FItems& Items)
{
    Impl = MakeUnique<FImpl>();
    Impl->Path = VehiclePath;
    Impl->VehicleName = Vehicle->GetStringField(TEXT("name"));
    Impl->Epoch = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    Impl->Request = MakeShared<FJsonObject>();
    Impl->Request->SetStringField(TEXT("op"), TEXT("read"));
    Impl->Request->SetObjectField(TEXT("vehicle"), Vehicle);
    Impl->Watches.FindOrAdd(Impl->Skeletal());
    Impl->Watches.FindOrAdd(Impl->Skeleton());
    Impl->Watches.FindOrAdd(Impl->Physics());
    for (const auto& V : Items)
    {
        const FObject& Item = V->AsObject();
        Impl->Update(Item->GetStringField(TEXT("id")), Item, true);
    }
    for (auto& P : Impl->Watches)
    {
        UObject* Asset = Impl->FindMesh(P.Key);
        Impl->BindMesh(Asset);
        P.Value.Stamp = SampleStamp(Asset);
    }
    Impl->Bind();
}
bool FWyItemCache::Matches(const FString& Path) const { return !Impl->Path.IsEmpty() && Impl->Path == Path; }
bool FWyItemCache::IsEmpty() const { return Impl->Entries.IsEmpty(); }
TSet<FString> FWyItemCache::IdsForPackage(const FString& Package) const
{
    const FString Key = Impl->KeyForPackage(Package);
    TSet<FString> Ids;
    for (const auto& P : Impl->Entries)
        if (P.Value.Package == Key) Ids.Add(P.Key);
    return Ids;
}
FString FWyItemCache::RevisionOf(const FString& Id) const
{
    const auto* E = Impl->Entries.Find(Id);
    return E ? E->Revision : FString();
}
TSet<FString> FWyItemCache::SharedReviewPackages(const TArray<FString>& Packages) const
{
    TSet<FString> Result;
    for (const FString& Package : Packages)
    {
        const FString Key = Impl->KeyForPackage(Package);
        const auto* Watch = Impl->Watches.Find(Key);
        if (!Watch || !(Key == Impl->Skeletal() || Key.StartsWith(Impl->Path / TEXT("StaticMesh/"))) ||
            IdsForPackage(Package).IsEmpty())
            continue;
        UObject* Mesh = Impl->FindMesh(Key);
        const auto Now = SampleStamp(Mesh);
        if (!Now.bValid || !Watch->Stamp.bValid || Now.Shared != Watch->Stamp.Shared)
            Result.Add(Mesh ? Mesh->GetOutermost()->GetName() : Package);
    }
    return Result;
}
FString FWyItemCache::GetCursor() const { return Impl->Epoch + TEXT(":") + LexToString(Impl->Sequence); }
void FWyItemCache::Tick(double DeadlineSeconds) { Impl->Advance(DeadlineSeconds); }

FString FWyItemCache::RecordHullWrite(const FString& KnownParent, const FItems& Items)
{
    const FString Parent = TEXT("BodyCollider");
    auto& Hulls = Impl->Hulls;
    if (!Hulls.bCertain || RevisionOf(Parent) != KnownParent)
    {
        Impl->Mark(Impl->Physics(), nullptr, true);
        return {};
    }
    TSet<FString> Written;
    for (const auto& Value : Items)
    {
        const auto Item = Value->AsObject();
        const FString Id = Item->GetStringField(TEXT("id"));
        if (!WyIsHullId(Id)) continue;
        const FString Name = Item->GetStringField(TEXT("name"));
        if (!Hulls.ByName.Contains(Name)) Hulls.Order.Add(Name);
        Hulls.ByName.Add(Name, Item->GetStringField(TEXT("revision")));
        Written.Add(Id);
    }
    if (Written.IsEmpty()) return {};
    const FString Key = Impl->Physics();
    const FString Version = Hulls.Revision();
    Impl->Entries.Add(Parent, FEntry{Key, Version, 0});
    Impl->Changes.Remove(Parent);
    Impl->DeliveredHulls.Reset();
    auto& Watch = Impl->Watches.FindOrAdd(Key);
    ++Watch.Generation;
    if (Key == Impl->CurrentPackage && Impl->Cancel) Impl->Cancel->Store(true);
    // Unrelated or native editor changes must still reach this peer on its next poll.
    if (!Watch.Dirty.bWhole && !Watch.Dirty.bUnknown && Watch.Dirty.KnownIds.Difference(Written).IsEmpty())
        Watch.Dirty = {};
    return Version;
}

void FWyItemCache::Record(const TSet<FString>& RequestedIds, const FItems& Items)
{
    if (Impl->Path.IsEmpty()) return;
    // The watched physics entry remains a single group. Individually read shapes
    // cannot acknowledge a simultaneous sibling edit or remove its pending delta.
    TSet<FString> Ids;
    for (const FString& Id : RequestedIds)
        if (!WyIsHullId(Id)) Ids.Add(Id);
    if (Ids.IsEmpty()) return;
    TSet<FString> Packages;
    for (const FString& Id : Ids) Packages.Add(Impl->PackageFor(Id));
    for (const FString& Key : Packages)
    {
        if (Key.IsEmpty()) continue;
        auto& Watch = Impl->Watches.FindOrAdd(Key);
        ++Watch.Generation;
        if (Key == Impl->CurrentPackage && Impl->Cancel) Impl->Cancel->Store(true);
        if (!Watch.Dirty.bPending || Watch.Dirty.bUnknown || Watch.Dirty.bWhole ||
            !Watch.Dirty.LodHints.IsEmpty()) continue;
        const auto Stamp = SampleStamp(Impl->FindMesh(Key));
        // If anything shared changed, a selected read cannot acknowledge unselected siblings.
        if (Stamp.bValid && Watch.Stamp.bValid && Stamp.Shared == Watch.Stamp.Shared &&
            Stamp.Lods.Num() == Watch.Stamp.Lods.Num())
        {
            TSet<int32> CoveredLods;
            for (const auto& Id : Ids)
                if (Impl->PackageFor(Id) == Key)
                {
                    int32 Lod = 0;
                    if (!PartOf(Id, Lod).IsEmpty()) CoveredLods.Add(Lod);
                }
            bool CoversStamps = true;
            for (int32 I = 0; I < Stamp.Lods.Num(); ++I)
                if (Stamp.Lods[I] != Watch.Stamp.Lods[I] && !CoveredLods.Contains(I))
                    CoversStamps = false;
            if (CoversStamps && Watch.Dirty.KnownIds.Difference(Ids).IsEmpty())
            {
                Watch.Stamp = Stamp;
                Watch.Dirty = {};
            }
        }
    }
    FItems GroupItems;
    for (const auto& Item : Items)
        if (Ids.Contains(Item->AsObject()->GetStringField(TEXT("id")))) GroupItems.Add(Item);
    Impl->Apply(Ids, GroupItems);
    for (const FString& Id : Ids) Impl->Changes.Remove(Id);
    if (Ids.Contains(TEXT("BodyCollider"))) Impl->DeliveredHulls.Reset();
}

TSharedPtr<FJsonObject> FWyItemCache::Poll(const FString& Cursor, bool bDiagnostics)
{
    auto Reply = MakeShared<FJsonObject>();
    FString Epoch, Number;
    uint64 Since = 0;
    const bool Reset = Impl->Path.IsEmpty() || Impl->bReset || !Cursor.Split(TEXT(":"), &Epoch, &Number) ||
                       Epoch != Impl->Epoch || !Number.IsNumeric() || !LexTryParseString(Since, *Number) ||
                       Since < Impl->Acknowledged || Since > Impl->Sequence;
    Reply->SetBoolField(TEXT("ok"), true);
    Reply->SetBoolField(TEXT("reset"), Reset);
    Reply->SetStringField(TEXT("cursor"), GetCursor());
    FItems Updates, Removed;
    if (!Reset)
    {
        if (Since > Impl->Acknowledged)
        {
            if (auto* Delta = Impl->Changes.Find(TEXT("BodyCollider")))
                if (const auto* AtCursor = Impl->DeliveredHulls.Find(Since)) Delta->HullBaseline = *AtCursor;
            for (auto It = Impl->DeliveredHulls.CreateIterator(); It; ++It)
                if (It.Key() <= Since) It.RemoveCurrent();
        }
        Impl->Acknowledged = Since;
        for (auto It = Impl->Changes.CreateIterator(); It; ++It)
        {
            if (It.Value().Sequence <= Since) { It.RemoveCurrent(); continue; }
            if (It.Value().Item) Updates.Add(MakeShared<FJsonValueObject>(It.Value().Item));
            else Removed.Add(MakeShared<FJsonValueString>(It.Key()));
            if (It.Value().HullBaseline)
            {
                Reply->SetObjectField(TEXT("hullChanges"), Impl->Hulls.ChangesFrom(It.Value().HullBaseline.GetValue()));
                Impl->DeliveredHulls.Add(Impl->Sequence, Impl->Hulls);
            }
        }
    }
    bool Pending = !Impl->CurrentPackage.IsEmpty() || Impl->bRescan.Load();
    for (const auto& P : Impl->Watches) Pending |= P.Value.Dirty.bPending;
    Reply->SetBoolField(TEXT("pending"), Pending && !Reset);
    if (bDiagnostics)
    {
        auto Info = MakeShared<FJsonObject>();
        Info->SetStringField(TEXT("package"), Impl->CurrentPackage);
        Info->SetStringField(TEXT("stage"), Impl->Worker.IsValid() ? TEXT("hashing") :
            Impl->Job ? TEXT("sampling") : Pending ? TEXT("queued") : TEXT("idle"));
        Info->SetNumberField(TEXT("samplingSteps"), Impl->SamplingSteps);
        Info->SetNumberField(TEXT("supersededJobs"), Impl->SupersededJobs);
        Reply->SetObjectField(TEXT("diagnostics"), Info);
    }
    Reply->SetArrayField(TEXT("items"), MoveTemp(Updates));
    Reply->SetArrayField(TEXT("removed"), MoveTemp(Removed));
    return Reply;
}

FWyCacheWriteScope::FWyCacheWriteScope(const FString& VehiclePath, const TSet<FString>& Ids)
    : Path(VehiclePath), ItemIds(Ids), Previous(ActiveWrite) { ActiveWrite = this; }

FWyCacheWriteScope::~FWyCacheWriteScope()
{
    for (auto* Peer : FWyItemCache::FImpl::Observers)
        if (Peer->Path == Path)
        {
            TSet<FString> Packages;
            for (const FString& Id : ItemIds) Packages.Add(Peer->PackageFor(Id));
            for (const FString& Key : Packages)
            {
                TSet<FString> Known;
                for (const FString& Id : ItemIds) if (Peer->PackageFor(Id) == Key) Known.Add(Id);
                Peer->Mark(Key, &Known);
            }
            if (ItemIds.Contains(TEXT("Root"))) Peer->Mark(Peer->Skeletal(), nullptr, true);
        }
    ActiveWrite = Previous;
}
