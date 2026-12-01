#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

// One editor-wide execution slot. No UE assets or client-owned callbacks are held here.
class FWyBridgeTaskQueue
{
public:
    TSharedPtr<FJsonObject> Control(uint64 Session, const FString& Op, const TSharedPtr<FJsonObject>& Request);
    bool TryBeginExecution(uint64 Session, const FString& Op, const TSharedPtr<FJsonObject>& Request, bool bIdentified);
    void EndExecution(uint64 Session);
    void RemoveSession(uint64 Session);
private:
    struct FEntry
    {
        uint64 Session;
        FString TaskId;
        bool bRunning;
    };
    FCriticalSection Mutex;
    TArray<FEntry> Entries;
};
