#include "BridgeVehicleBlueprint.h"
#include "BridgeVehicleLODSync.h"

#include "Algo/StableSort.h"
#include "Animation/AnimBlueprint.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "BlueprintEditorSettings.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "Misc/ScopedSlowTask.h"
#include "ScopedTransaction.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"

namespace
{
// Keep the SCS nodes themselves (including their variable GUIDs, sockets and child links).
// An undo must also recompile the generated member types, not just restore the node pointers.
class FVehicleMeshChange final : public FCommandChange
{
    TMap<TObjectPtr<UObject>, TObjectPtr<UObject>> Copies;
    bool bRolledBack = false;
    bool bSyncApplied = false;

public:
    FWyVehicleLODSync Sync;

    bool Prepare(const TArray<USCS_Node*>& Nodes, UClass* NewClass)
    {
        // Stage the whole Blueprint before displacing any template. Include instanced subobjects
        // in the replacement map so references between templates survive the change too.
        TGuardValue<ITransaction*> NoNestedUndo(GUndo, nullptr);
        TMap<UObject*, UObject*> Created;
        for (USCS_Node* Node : Nodes)
        {
            FObjectDuplicationParameters Params(Node->ComponentTemplate, GetTransientPackage());
            Params.DestClass = NewClass;
            Params.ApplyFlags = RF_ArchetypeObject | RF_Transactional;
            Params.CreatedObjects = &Created;
            UObject* Copy = StaticDuplicateObjectEx(Params);
            if (!Copy || Copy->GetClass() != NewClass)
                return false;
            Created.Add(Node->ComponentTemplate, Copy);
        }
        for (const auto& Pair : Created)
            Copies.Add(Pair.Key, Pair.Value);
        return true;
    }

    void RollBack(UBlueprint* Blueprint)
    {
        Revert(Blueprint);
        Copies.Reset();
        bRolledBack = true;
    }

    bool HasExpired(UObject*) const override { return bRolledBack; }
    void Apply(UObject* Object) override { SwapTemplates(CastChecked<UBlueprint>(Object), true); }
    void Revert(UObject* Object) override { SwapTemplates(CastChecked<UBlueprint>(Object), false); }
    void AddReferencedObjects(FReferenceCollector& Collector) override
    {
        Collector.AddReferencedObjects(Copies);
        Sync.AddReferencedObjects(Collector);
    }
    FString ToString() const override { return TEXT("WyVehicle mesh replacement and LOD sync"); }
    bool HasValidSync(UBlueprint* Blueprint) const { return bSyncApplied && Sync.Matches(Blueprint); }

private:
    void SwapTemplates(UBlueprint* Blueprint, bool bForward)
    {
        // The change owns both sets. Do not also serialize the renames or compiler intermediates.
        TGuardValue<ITransaction*> NoNestedUndo(GUndo, nullptr);
        TGuardValue<TEnumAsByte<ESaveOnCompile>> NoAutoSave(GetMutableDefault<UBlueprintEditorSettings>()->SaveOnCompile, SoC_Never);
        if (!Copies.IsEmpty())
            ReplaceReferences(Blueprint, bForward);
        if (bForward)
            bSyncApplied = Sync.Apply(Blueprint);
        else if (bSyncApplied)
            Sync.Revert(Blueprint);

        // Both templates stay alive for undo. A global object replacement notification
        // would merge their editor element handles. Let the Blueprint refresh its editors.
        FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
        FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave |
            EBlueprintCompileOptions::SkipGarbageCollection);
    }

    void ReplaceReferences(UBlueprint* Blueprint, bool bForward)
    {
        TMap<UObject*, UObject*> Replacements;
        for (const auto& Pair : Copies)
            Replacements.Add(bForward ? Pair.Key.Get() : Pair.Value.Get(), bForward ? Pair.Value.Get() : Pair.Key.Get());

        constexpr ERenameFlags Flags = REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty;
        for (USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
        {
            UActorComponent* Old = Node ? Node->ComponentTemplate.Get() : nullptr;
            UActorComponent* New = Cast<UActorComponent>(Replacements.FindRef(Old));
            if (!New)
                continue;
            UObject* Outer = Old->GetOuter();
            const FString Name = Old->GetName();
            Old->Rename(nullptr, GetTransientPackage(), Flags);
            New->Rename(*Name, Outer, Flags);
            Node->ComponentClass = New->GetClass();
            Node->ComponentTemplate = New;
        }

        TArray<UObject*> Roots;
        GetObjectsWithPackage(Blueprint->GetPackage(), Roots, EGetObjectsFlags::None);
        for (UObject* Root : Roots)
        {
            FArchiveReplaceObjectRef<UObject> Replace(Root, Replacements,
                EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
        }
    }
};

struct FVehicleUpdateResult
{
    int32 MeshCount = 0;
    bool bSyncAdded = false;
    bool bSyncUpdated = false;
};

bool UpdateVehicle(UBlueprint* Blueprint, UClass* NewClass, FVehicleUpdateResult& Result, FString& Error)
{
    if (!Blueprint->GeneratedClass || !Blueprint->SimpleConstructionScript || Blueprint->Status == BS_Error)
    {
        Error = TEXT("蓝图未能正常编译，请先修复蓝图。");
        return false;
    }
    TArray<USCS_Node*> Nodes;
    for (USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
    {
        // Only upgrade locally declared, plain static meshes. Preserve existing custom subclasses.
        if (!Node || Node->ComponentClass != UStaticMeshComponent::StaticClass())
            continue;
        if (!Node->ComponentTemplate || Node->ComponentTemplate->GetClass() != Node->ComponentClass ||
            Node->GetVariableName().IsNone() || Node->ComponentTemplate->GetOuter() != Blueprint->GeneratedClass)
        {
            Error = FString::Printf(TEXT("组件 %s 的模板无效。"), *Node->GetVariableName().ToString());
            return false;
        }
        Nodes.Add(Node);
    }
    auto Pending = MakeUnique<FVehicleMeshChange>();
    FVehicleMeshChange& Change = *Pending;
    if (!Change.Sync.Prepare(Blueprint, true, Error))
        return false;
    if (Nodes.IsEmpty() && !Change.Sync.NeedsUpdate())
        return true;

    const bool bWasDirty = Blueprint->GetPackage()->IsDirty();
    if (!Change.Prepare(Nodes, NewClass))
    {
        Error = TEXT("复制组件模板失败。");
        return false;
    }
    // The compiler runs with GUndo suspended, so SetDirtyFlag won't mark the package
    // transactional for us. StoreUndo only captures dirty state on transactional packages.
    Blueprint->GetPackage()->SetFlags(RF_Transactional);
    GUndo->StoreUndo(Blueprint, MoveTemp(Pending));
    Change.Apply(Blueprint);
    const bool bCompiled = Blueprint->GeneratedClass && Blueprint->Status != BS_Error;
    if (!bCompiled || !Change.HasValidSync(Blueprint) || Nodes.ContainsByPredicate([&](const USCS_Node* Node) {
        const auto* Variable = FindFProperty<FObjectPropertyBase>(Blueprint->GeneratedClass, Node->GetVariableName());
        return Node->ComponentClass != NewClass || !Node->ComponentTemplate ||
            Node->ComponentTemplate->GetClass() != NewClass || !Variable || Variable->PropertyClass != NewClass;
    }))
    {
        Change.RollBack(Blueprint);
        Blueprint->GetPackage()->SetDirtyFlag(bWasDirty);
        Error = Blueprint->Status == BS_Error ? TEXT("恢复组件后蓝图仍有编译错误，请查看输出日志。")
                                              : TEXT("编译或组件及 LOD 同步校验失败，已恢复原配置。请查看输出日志。");
        return false;
    }
    Result.MeshCount = Nodes.Num();
    Result.bSyncAdded = Change.Sync.IsNew();
    Result.bSyncUpdated = Change.Sync.NeedsUpdate() && !Result.bSyncAdded;
    return true;
}
}

bool WyReplaceVehicleStaticMeshes(FText& Summary, FText& Details)
{
    Details = FText::GetEmpty();
    if (!GEditor || GEditor->PlayWorld)
    {
        Summary = INVTEXT("请在结束运行或模拟后再替换车辆组件。");
        return false;
    }
    if (!WyVehicleParentClass())
    {
        Summary = INVTEXT("未加载望月车辆父类 WYAutomobileCS，请检查 UnrealSharp 脚本。");
        return false;
    }
    FString Error;
    UClass* NewClass = WyResolveSyncedStaticMeshClass(Error);
    if (!NewClass)
    {
        Summary = FText::FromString(Error);
        return false;
    }

    FScopedSlowTask Progress(2.f, INVTEXT("查找望月车辆蓝图"));
    Progress.MakeDialogDelayed(.35f);
    auto& Registry = FAssetRegistryModule::GetRegistry();
    const FString Root = TEXT("/Game/Vehicle");
    if (Registry.IsLoadingAssets())
        Registry.ScanPathsSynchronous({Root});
    FARFilter Filter;
    Filter.PackagePaths.Add(FName(*Root));
    Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
    Filter.bRecursivePaths = Filter.bRecursiveClasses = true;
    Filter.RecursiveClassPathsExclusionSet.Add(UAnimBlueprint::StaticClass()->GetClassPathName());
    TArray<FAssetData> Assets;
    if (!Registry.GetAssets(Filter, Assets))
    {
        Summary = INVTEXT("查询 /Game/Vehicle 资产失败。");
        return false;
    }
    Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });
    TArray<TStrongObjectPtr<UBlueprint>> Vehicles;
    TArray<FString> Lines;
    int32 Failed = 0, Changed = 0, Total = 0, AddedSync = 0, UpdatedSync = 0;
    FName Previous;
    for (const FAssetData& Asset : Assets)
    {
        Progress.EnterProgressFrame(1.f / Assets.Num(), FText::FromName(Asset.PackageName));
        if (Asset.PackageName == Previous)
            continue;
        Previous = Asset.PackageName;
        UBlueprint* Blueprint = Cast<UBlueprint>(Asset.GetAsset());
        if (!Blueprint || !Blueprint->ParentClass)
        {
            ++Failed;
            Lines.Add(TEXT("加载失败    ") + Asset.PackageName.ToString());
        }
        else if (WyIsVehicleBlueprint(Blueprint))
            Vehicles.Emplace(Blueprint);
    }

    // A child should see the parent's new controller before deciding whether it needs an override.
    Algo::StableSortBy(Vehicles, [](const TStrongObjectPtr<UBlueprint>& Vehicle) {
        int32 Depth = 0;
        for (UClass* Parent = Vehicle->ParentClass; Parent; Parent = Parent->GetSuperClass())
            ++Depth;
        return Depth;
    });
    FScopedTransaction Transaction(INVTEXT("批量替换车辆静态网格体组件并配置 LOD 同步"));
    if (!Transaction.IsOutstanding() || !GUndo)
    {
        Summary = INVTEXT("无法开始撤销事务，未修改车辆蓝图。");
        return false;
    }
    for (const auto& Vehicle : Vehicles)
    {
        const FString Path = Vehicle->GetPackage()->GetName();
        Progress.EnterProgressFrame(1.f / Vehicles.Num(), FText::FromString(Path));
        FVehicleUpdateResult Result;
        if (!UpdateVehicle(Vehicle.Get(), NewClass, Result, Error))
        {
            ++Failed;
            Lines.Add(FString::Printf(TEXT("失败    %s    %s"), *Path, *Error));
        }
        else if (Result.MeshCount || Result.bSyncAdded || Result.bSyncUpdated)
        {
            ++Changed;
            Total += Result.MeshCount;
            AddedSync += Result.bSyncAdded;
            UpdatedSync += Result.bSyncUpdated;
            const TCHAR* SyncStatus = Result.bSyncAdded ? TEXT("新增") : Result.bSyncUpdated ? TEXT("更新") : TEXT("保持");
            Lines.Add(FString::Printf(TEXT("替换 %d 个静态组件，%s LODSync    %s"), Result.MeshCount, SyncStatus, *Path));
        }
        else
            Lines.Add(TEXT("无需修改    ") + Path);
    }
    if (!Changed)
        Transaction.Cancel();
    Summary = FText::FromString(FString::Printf(
        TEXT("找到 %d 个车辆蓝图，已修改 %d 个，共替换 %d 个静态组件，新增 %d 个 LODSync，更新 %d 个 LODSync，失败 %d 项。"),
        Vehicles.Num(), Changed, Total, AddedSync, UpdatedSync, Failed));
    Details = FText::FromString(FString::Join(Lines, TEXT("\n")));
    return Failed == 0;
}
