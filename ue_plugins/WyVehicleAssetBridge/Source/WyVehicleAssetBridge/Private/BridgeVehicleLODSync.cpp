#include "BridgeVehicleLODSync.h"

#include "Components/MeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/InheritableComponentHandler.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "GameFramework/Actor.h"
#include "LODSyncInterface.h"

namespace
{
constexpr ERenameFlags SyncRenameFlags = REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty;
}

bool FWyVehicleLODSync::Prepare(UBlueprint* Blueprint, bool bUpgradeStaticMeshes, FString& Error)
{
    auto* Class = Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass);
    AActor* CDO = Class ? Class->GetDefaultObject<AActor>() : nullptr;
    const auto* Body = CDO ? Cast<USkeletalMeshComponent>(CDO->GetDefaultSubobjectByName(TEXT("Mesh Component"))) : nullptr;
    if (!Body || !Cast<ILODSyncInterface>(Body))
    {
        Error = TEXT("找不到可驱动 LOD 的车身骨骼网格体 Mesh Component。");
        return false;
    }

    // LODSync looks up instantiated primitive components by name. SCS templates
    // have a _GEN_VARIABLE suffix that is absent from the instance name.
    TArray<FName> Followers;
    int32 Controllers = 0;
    auto Visit = [&](UActorComponent* Component, FName Name, USCS_Node* Source)
    {
        if (!Component || Component == Body || Name.IsNone())
            return;
        if (Component->IsA<ULODSyncComponent>())
        {
            ++Controllers;
            Node = Source;
            if (!Source)
                NativeName = Name;
        }
        else if (Component->IsA<UMeshComponent>() && Name != Body->GetFName())
        {
            // During batch preflight the local static templates have yet to be swapped.
            const bool bWillUpgrade = bUpgradeStaticMeshes && Source && Source->GetSCS() == Blueprint->SimpleConstructionScript
                && Source->ComponentClass == UStaticMeshComponent::StaticClass();
            if (bWillUpgrade || Cast<ILODSyncInterface>(Component))
                Followers.AddUnique(Name);
        }
    };
    for (UActorComponent* Component : CDO->GetComponents())
        if (Component)
            Visit(Component, Component->GetFName(), nullptr);

    TArray<UBlueprintGeneratedClass*> Hierarchy;
    UBlueprint::GetBlueprintHierarchyFromClass(Class, Hierarchy);
    for (UBlueprintGeneratedClass* Level : Hierarchy)
    {
        USimpleConstructionScript* SCS = Level == Class ? Blueprint->SimpleConstructionScript.Get() : Level->SimpleConstructionScript.Get();
        if (!SCS)
            continue;
        for (USCS_Node* Source : SCS->GetAllNodes())
        {
            if (!Source)
                continue;
            UActorComponent* Template = Source->GetActualComponentTemplate(Class);
            if (Source->ComponentClass && Source->ComponentClass->IsChildOf(ULODSyncComponent::StaticClass()) &&
                (!Cast<ULODSyncComponent>(Template) || Source->GetVariableName().IsNone()))
            {
                Error = TEXT("已有的 LODSyncComponent 模板无效。");
                return false;
            }
            Visit(Template, Source->GetVariableName(), Source);
        }
    }
    if (Controllers > 1)
    {
        Error = TEXT("存在多个 LODSyncComponent，请先确认保留哪个同步组件。");
        return false;
    }

    Desired.Emplace(Body->GetFName(), ESyncOption::Drive);
    Followers.Sort(FNameLexicalLess());
    for (FName Name : Followers)
        Desired.Emplace(Name, ESyncOption::Passive);

    if (!Controllers)
        Action = EAction::Add;
    else if (!Matches(Blueprint))
    {
        ULODSyncComponent* Sync = Resolve(Blueprint);
        if (!Sync)
        {
            Error = TEXT("无法读取已有的 LODSyncComponent。");
            return false;
        }
        // Never edit a parent's template when a child has its own additional meshes.
        Action = Node && Sync->GetPackage() != Blueprint->GetPackage() ? EAction::Override : EAction::Edit;
        Previous = Sync->ComponentsToSync;
        PreviousNum = Sync->NumLODs;
        PreviousForced = Sync->ForcedLOD;
        PreviousMin = Sync->MinLOD;
        bPreviousTick = Sync->PrimaryComponentTick.bStartWithTickEnabled;
    }
    return true;
}

ULODSyncComponent* FWyVehicleLODSync::Resolve(UBlueprint* Blueprint) const
{
    auto* Class = Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass);
    if (!Class)
        return nullptr;
    if (Node)
        return Cast<ULODSyncComponent>(Node->GetActualComponentTemplate(Class));
    return Cast<ULODSyncComponent>(Class->GetDefaultObject()->GetDefaultSubobjectByName(NativeName));
}

bool FWyVehicleLODSync::Matches(UBlueprint* Blueprint) const
{
    const ULODSyncComponent* Sync = Resolve(Blueprint);
    if (!Sync || Sync->NumLODs != -1 || Sync->ForcedLOD != -1 || Sync->MinLOD != 0 ||
        !Sync->PrimaryComponentTick.bStartWithTickEnabled || Sync->ComponentsToSync.Num() != Desired.Num())
        return false;
    // Order has no effect with a single driver. Avoid dirtying correctly configured assets.
    for (const FComponentSync& Entry : Desired)
        if (!Sync->ComponentsToSync.ContainsByPredicate([&](const FComponentSync& Item) {
            return Item.Name == Entry.Name && Item.SyncOption == Entry.SyncOption;
        }))
            return false;
    return true;
}

bool FWyVehicleLODSync::Apply(UBlueprint* Blueprint)
{
    if (!NeedsUpdate())
        return true;
    ULODSyncComponent* Sync = nullptr;
    if (IsNew())
    {
        USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
        if (!Node)
            Node = SCS->CreateNode(ULODSyncComponent::StaticClass(), TEXT("LODSync"));
        Sync = Node ? Cast<ULODSyncComponent>(Node->ComponentTemplate) : nullptr;
        if (!Sync)
            return false;
        if (Sync->GetOuter() == GetTransientPackage())
        {
            const FString Name = Node->GetVariableName().ToString() + USimpleConstructionScript::ComponentTemplateNameSuffix;
            if (!Sync->Rename(*Name, Blueprint->GeneratedClass, SyncRenameFlags))
                return false;
        }
        SCS->AddNode(Node);
    }
    else if (Action == EAction::Override)
    {
        auto* Handler = Blueprint->GetInheritableComponentHandler(true);
        if (Handler && Node)
        {
            Handler->Modify();
            Sync = Cast<ULODSyncComponent>(Handler->CreateOverridenComponentTemplate(FComponentKey(Node)));
        }
    }
    else
        Sync = Resolve(Blueprint);
    if (!Sync)
        return false;

    Sync->Modify();
    Sync->NumLODs = -1;
    Sync->ForcedLOD = -1;
    Sync->MinLOD = 0;
    Sync->PrimaryComponentTick.bStartWithTickEnabled = true;
    Sync->ComponentsToSync = Desired;
    return true;
}

void FWyVehicleLODSync::Revert(UBlueprint* Blueprint)
{
    if (IsNew() && Node)
    {
        Blueprint->SimpleConstructionScript->RemoveNode(Node, false);
        Node->ComponentTemplate->Rename(nullptr, GetTransientPackage(), SyncRenameFlags);
    }
    else if (Action == EAction::Override)
    {
        if (auto* Handler = Blueprint->GetInheritableComponentHandler(false))
            Handler->RemoveOverridenComponentTemplate(FComponentKey(Node));
    }
    else if (Action == EAction::Edit)
    {
        if (ULODSyncComponent* Sync = Resolve(Blueprint))
        {
            Sync->ComponentsToSync = Previous;
            Sync->NumLODs = PreviousNum;
            Sync->ForcedLOD = PreviousForced;
            Sync->MinLOD = PreviousMin;
            Sync->PrimaryComponentTick.bStartWithTickEnabled = bPreviousTick;
        }
    }
}

void FWyVehicleLODSync::AddReferencedObjects(FReferenceCollector& Collector)
{
    Collector.AddReferencedObject(Node);
}
