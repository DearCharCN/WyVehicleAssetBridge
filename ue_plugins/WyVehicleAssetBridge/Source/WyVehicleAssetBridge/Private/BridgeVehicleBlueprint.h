#pragma once

#include "CoreMinimal.h"

class UAnimBlueprint;
class UBlueprint;
class USkeletalMesh;
class UStaticMesh;

enum class EWyWheelPart { Hub, Tire, Brake };

const TCHAR* WyWheelMeshPartName(EWyWheelPart Part, bool bFront);
UStaticMesh* WyFindWheelPartAsset(const UBlueprint* Blueprint, const USkeletalMesh* BodyMesh,
                                  EWyWheelPart Part, int32 WheelIndex, FText& Reason);
bool WyIsVehicleBlueprint(const UBlueprint* Blueprint);
bool WyCanAddWheelPart(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex, FText& Reason);
bool WyAddWheelPart(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex, FText& Reason);

UClass* WyResolveVehicleParent(FString& Error);
bool WyCreateVehicleBlueprint(UPackage* Outer, FName Name, UClass* ParentClass, USkeletalMesh* Mesh,
                              UAnimBlueprint* Anim, UStaticMesh* Hub, UStaticMesh* Tire, UStaticMesh* FrontBrake,
                              UStaticMesh* RearBrake, UBlueprint*& OutBlueprint, FString& Error);
