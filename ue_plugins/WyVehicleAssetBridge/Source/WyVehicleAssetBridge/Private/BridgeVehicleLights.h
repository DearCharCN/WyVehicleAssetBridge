#pragma once

#include "CoreMinimal.h"

class UBlueprint;

// Querying the menu must never open the placement dialog or modify assets.
bool WyCanCreateHeadlights(UBlueprint* Blueprint, FText& Reason);
bool WyCreateHeadlights(UBlueprint* Blueprint, FText& Message);
