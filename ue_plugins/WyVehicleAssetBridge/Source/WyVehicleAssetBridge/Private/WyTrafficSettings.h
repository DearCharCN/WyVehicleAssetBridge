#pragma once

#include "CoreMinimal.h"

namespace WyTrafficSettings
{
// Mesh arguments are long package names. Result contains the outcome for the tool panel.
bool Apply(const FString& ModelName, const FString& SkeletalMeshPackage, const FString& ProxyMeshPackage, FText& Result);
}
