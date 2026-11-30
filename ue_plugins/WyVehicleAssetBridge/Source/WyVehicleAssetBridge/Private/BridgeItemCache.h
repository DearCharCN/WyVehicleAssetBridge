#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

// Owned by a connected editor peer. All public methods except CalculateRevision run on the game thread.
class FWyItemCache
{
public:
    FWyItemCache();
    ~FWyItemCache();
    FWyItemCache(const FWyItemCache&) = delete;
    FWyItemCache& operator=(const FWyItemCache&) = delete;

    // Item must be owned by the caller. Collision snapshots also receive per-hull identities and order.
    static FString CalculateRevision(const TSharedPtr<FJsonObject>& Item);
    static void FinishBackgroundWork();
    void Seed(const TSharedPtr<FJsonObject>& Vehicle, const FString& VehiclePath,
              const TArray<TSharedPtr<FJsonValue>>& StampedItems);
    bool Matches(const FString& VehiclePath) const;
    bool IsEmpty() const;
    TSet<FString> SharedReviewPackages(const TArray<FString>& TouchedPackages) const;
    TSet<FString> IdsForPackage(const FString& Package) const;
    FString RevisionOf(const FString& Id) const;
    FString GetCursor() const;
    void Record(const TSet<FString>& RequestedIds, const TArray<TSharedPtr<FJsonValue>>& StampedItems);
    // Fold only confirmed child writes into the aggregate version the peer actually saw.
    FString RecordHullWrite(const FString& KnownParent, const TArray<TSharedPtr<FJsonValue>>& StampedItems);
    TSharedPtr<FJsonObject> Poll(const FString& Cursor, bool bDiagnostics = false);
    void Tick(double DeadlineSeconds);

private:
    struct FImpl;
    TUniquePtr<FImpl> Impl;
    friend class FWyCacheWriteScope;
};

// While on the game thread, narrow bridge-owned mesh notifications to the requested parts if shared
// asset properties are unchanged. All watching peers still receive invalidations.
class FWyCacheWriteScope
{
public:
    FWyCacheWriteScope(const FString& VehiclePath, const TSet<FString>& Ids);
    ~FWyCacheWriteScope();
    FWyCacheWriteScope(const FWyCacheWriteScope&) = delete;
    FWyCacheWriteScope& operator=(const FWyCacheWriteScope&) = delete;
    const FString Path;
    const TSet<FString> ItemIds;
private:
    const FWyCacheWriteScope* Previous;
};
