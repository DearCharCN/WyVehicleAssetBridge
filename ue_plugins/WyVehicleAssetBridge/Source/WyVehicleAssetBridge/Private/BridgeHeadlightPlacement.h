#pragma once

#include "CoreMinimal.h"

class USkeletalMeshComponent;

// Reference-pose mesh space in cm. X points forward, negative Y is left.
bool WyEstimateHeadlights(USkeletalMeshComponent* Body, FVector& Left, FVector& Right);

// A null side is already placed. Outputs are only written after confirmation.
bool WyConfirmHeadlights(USkeletalMeshComponent* Body, bool bEstimated, FVector* Left, FVector* Right);
