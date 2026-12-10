#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;
class USkeletalMesh;
class UStaticMesh;

struct FWyTrafficPaths
{
    FString VehicleName;
    FString BlueprintPackage;
    FString BodyPackage;
    FString ProxyPackage;
    FString FrontWheelPackage;
    FString RearWheelPackage;
};

struct FWyTrafficMeshPart
{
    UStaticMesh* StaticMesh = nullptr;
    USkeletalMesh* SkeletalMesh = nullptr;
    FTransform Transform = FTransform::Identity;
    TArray<UMaterialInterface*> Materials;
};

bool WyGetTrafficPaths(const FString& Folder, FWyTrafficPaths& Out);
bool WyGatherTrafficProxy(const FWyTrafficPaths& Paths, TArray<FWyTrafficMeshPart>& Parts, FText& Error);
bool WyGatherTrafficWheels(const FWyTrafficPaths& Paths, TArray<FWyTrafficMeshPart>& Front,
                           TArray<FWyTrafficMeshPart>& Rear, FText& Error);
