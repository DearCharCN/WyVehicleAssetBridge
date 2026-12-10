#pragma once

#include "CoreMinimal.h"

struct FWyTrafficPaths;

bool WyBakeTrafficProxy(const FWyTrafficPaths& Paths, FText& Error);
bool WyBakeTrafficWheels(const FWyTrafficPaths& Paths, FText& Error);
