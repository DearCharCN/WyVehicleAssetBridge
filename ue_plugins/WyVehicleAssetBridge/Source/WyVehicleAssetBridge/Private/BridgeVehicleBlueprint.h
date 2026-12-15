#pragma once

#include "CoreMinimal.h"

class UAnimBlueprint;
class UBlueprint;
class USkeletalMesh;
class UStaticMesh;

enum class EWyWheelPart { Hub, Tire, Brake };

struct FWyWheelMeshNames
{
    const TCHAR* Preferred;
    const TCHAR* Fallback;
};
FWyWheelMeshNames WyWheelMeshNames(EWyWheelPart Part, bool bFront);

struct FWyAxleMeshes
{
    UStaticMesh* Hub;
    UStaticMesh* Tire;
    UStaticMesh* Brake;
};
UStaticMesh* WyFindWheelPartAsset(const UBlueprint* Blueprint, const USkeletalMesh* BodyMesh,
                                  EWyWheelPart Part, int32 WheelIndex, FText& Reason);
UClass* WyVehicleParentClass();
UClass* WyResolveSyncedStaticMeshClass(FString& Error);
bool WyIsVehicleBlueprint(const UBlueprint* Blueprint);
bool WyReplaceVehicleStaticMeshes(FText& Summary, FText& Details);
bool WyCanAddWheelPart(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex, FText& Reason);
bool WyAddWheelPart(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex, FText& Reason);

UClass* WyResolveVehicleParent(FString& Error);
bool WyCreateVehicleBlueprint(UPackage* Outer, FName Name, UClass* ParentClass, USkeletalMesh* Mesh,
                              UAnimBlueprint* Anim, const FWyAxleMeshes& Front, const FWyAxleMeshes& Rear,
                              UBlueprint*& OutBlueprint, FString& Error);
