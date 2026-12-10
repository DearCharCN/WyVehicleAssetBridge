#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

// The cross product is twice the triangle area (cm²). FVector::Normalize's
// default squared-length threshold rejects valid narrow facets on vehicle hulls.
inline bool WyHullFaceNormal(const FVector& A, const FVector& B, const FVector& C, FVector& Normal)
{
    Normal = FVector::CrossProduct(B - A, C - A);
    const double TwiceArea = Normal.Size();
    if (!FMath::IsFinite(TwiceArea) || TwiceArea <= 1.e-15)
        return false;
    Normal /= TwiceArea;
    return true;
}

// Must run on the editor game thread. Writes modify live assets and participate
// in the editor undo transaction; packages are deliberately not saved here.
TSharedPtr<FJsonObject> WyHandleAssets(const TSharedPtr<FJsonObject> &Request);
// Record a fully initialized new asset in the registry and the active editor transaction.
void WyRegisterCreatedAsset(UObject* Asset, bool bWasPackageDirty);
FString WyVehicleRootForFolder(const FString& Folder);
TSharedPtr<FJsonObject> WyBuildVehicleHulls(const TSharedPtr<FJsonObject> &Request);
// Pure geometry in the caller's local centimetre frame. No editor objects or asset cache access.
TSharedPtr<FJsonObject> WyCollapseHulls(const TSharedPtr<FJsonObject>& Request);

inline constexpr TCHAR WyHullPrefix[] = TEXT("BodyCollider/");
inline bool WyIsHullId(const FString& Id)
{
    return Id.StartsWith(WyHullPrefix, ESearchCase::CaseSensitive);
}

struct FWyAssetReadScope
{
    TSet<FString> ItemIds;
    FString Package;
    TOptional<int32> Lod;
    bool bFullVehicle = false;
};

// All access to live assets, including Step, belongs to the game thread.
// An empty selection reads nothing. A missing selected ID is absent from items.
class IWyVehicleReadJob
{
  public:
    virtual ~IWyVehicleReadJob() = default;
    virtual bool Step(double DeadlineSeconds) = 0;
    virtual TSharedPtr<FJsonObject> GetResult() const = 0;
};
TUniquePtr<IWyVehicleReadJob> WyBeginVehicleRead(const TSharedPtr<FJsonObject>& Request,
                                                 const FWyAssetReadScope& Scope);
TSharedPtr<FJsonObject> WyReadVehicleItems(const TSharedPtr<FJsonObject>& Request, const FWyAssetReadScope& Scope);
bool WyVehicleLodStamps(UObject* LoadedAsset, TArray<FString>& OrderedLodIds, FString& SharedSignature);

// Scene nodes and wheel component names use the logical part; only UE assets carry SM_.
inline FString WyStaticMeshPartName(FString AssetName)
{
    AssetName.RemoveFromStart(TEXT("SM_"), ESearchCase::CaseSensitive);
    return AssetName;
}

// All model-part classifiers use the same optional four-digit variation suffix.
inline FString WyVehiclePartBase(const FString& Name)
{
    const int32 Separator = Name.Len() - 5;
    if (Separator <= 0 || Name[Separator] != TCHAR('_'))
        return Name;
    for (int32 I = Separator + 1; I < Name.Len(); ++I)
        if (Name[I] < TCHAR('0') || Name[I] > TCHAR('9'))
            return Name;
    return Name.Left(Separator);
}

inline bool WyIsHubBase(const FString& Base)
{
    return Base == TEXT("Hub") || Base == TEXT("HubF") || Base == TEXT("HubB");
}

inline bool WyIsTireBase(const FString& Base)
{
    return Base == TEXT("Tire") || Base == TEXT("TireF") || Base == TEXT("TireB");
}

inline bool WyIsStaticWheelPart(const FString& Name)
{
    const FString Base = WyVehiclePartBase(Name);
    return Base.Len() != Name.Len() ? WyIsHubBase(Base) || WyIsTireBase(Base)
                                    : Base == TEXT("BrakeB") || Base == TEXT("BrakeR") || Base == TEXT("BrakeF");
}
