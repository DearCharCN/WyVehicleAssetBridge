#pragma once

#include "CoreMinimal.h"
#include "Components/LODSyncComponent.h"

class UBlueprint;
class USCS_Node;

// The batch command keeps this state across undo/redo, including the original
// component node if we added one. New vehicles and wheel edits use it once.
class FWyVehicleLODSync
{
public:
    bool Prepare(UBlueprint* Blueprint, bool bUpgradeStaticMeshes, FString& Error);
    bool Apply(UBlueprint* Blueprint);
    void Revert(UBlueprint* Blueprint);
    void AddReferencedObjects(FReferenceCollector& Collector);
    bool Matches(UBlueprint* Blueprint) const;
    bool NeedsUpdate() const { return Action != EAction::None; }
    bool IsNew() const { return Action == EAction::Add; }

private:
    enum class EAction { None, Add, Edit, Override };
    EAction Action = EAction::None;
    TObjectPtr<USCS_Node> Node = nullptr;
    FName NativeName;
    TArray<FComponentSync> Desired;

    TArray<FComponentSync> Previous;
    int32 PreviousNum = -1;
    int32 PreviousForced = -1;
    int32 PreviousMin = 0;
    bool bPreviousTick = true;

    ULODSyncComponent* Resolve(UBlueprint* Blueprint) const;
};
