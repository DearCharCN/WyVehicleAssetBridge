#pragma once

#include "CoreMinimal.h"

struct FWyTrafficPaths;

namespace WyTrafficSettings
{
bool Apply(const FWyTrafficPaths& Paths, FText& Result);
}
