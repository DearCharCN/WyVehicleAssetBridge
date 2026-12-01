#include "BridgeTaskQueue.h"
#include "Misc/ScopeLock.h"

namespace
{
TSharedPtr<FJsonObject> TaskReply(const TCHAR* State, const TCHAR* Error = nullptr)
{
    auto Reply = MakeShared<FJsonObject>();
    Reply->SetBoolField(TEXT("ok"), Error == nullptr);
    if (Error)
        Reply->SetStringField(TEXT("error"), Error);
    else
        Reply->SetStringField(TEXT("state"), State);
    return Reply;
}
}

TSharedPtr<FJsonObject> FWyBridgeTaskQueue::Control(uint64 Session, const FString& Op, const TSharedPtr<FJsonObject>& Request)
{
    if (Op != TEXT("beginTask") && Op != TEXT("taskStatus") && Op != TEXT("startTask") &&
        Op != TEXT("endTask") && Op != TEXT("cancelTask"))
        return nullptr;
    FString Id;
    if (!Request->TryGetStringField(TEXT("taskId"), Id) || Id.IsEmpty() || Id.Len() > 128)
        return TaskReply(nullptr, TEXT("传输任务标识无效。"));
    FScopeLock Lock(&Mutex);
    int32 Index = Entries.IndexOfByPredicate([Session](const FEntry& E) { return E.Session == Session; });
    if (Op == TEXT("beginTask") && Index == INDEX_NONE)
        Index = Entries.Add({Session, Id, Entries.IsEmpty()});
    if (Index == INDEX_NONE || Entries[Index].TaskId != Id)
        return TaskReply(nullptr, TEXT("当前连接没有对应的传输任务。"));
    FEntry& Entry = Entries[Index];
    if (Op == TEXT("startTask"))
    {
        if (Index != 0)
            return TaskReply(nullptr, TEXT("前方仍有任务，请继续等待。"));
        Entry.bRunning = true;
    }
    if (Op == TEXT("cancelTask") || Op == TEXT("endTask"))
    {
        const bool bCancel = Op == TEXT("cancelTask");
        if (bCancel && Entry.bRunning)
            return TaskReply(nullptr, TEXT("任务已经开始执行。"));
        if (!bCancel && !Entry.bRunning)
            return TaskReply(nullptr, TEXT("等待中的任务只能取消。"));
        Entries.RemoveAt(Index);
        return TaskReply(bCancel ? TEXT("cancelled") : TEXT("finished"));
    }
    // A waiting client at the head must acknowledge start. Until then a click
    // on its still-visible Cancel button wins, even if the previous owner just finished.
    auto Result = TaskReply(Entry.bRunning ? TEXT("running") : Index == 0 ? TEXT("ready") : TEXT("queued"));
    Result->SetNumberField(TEXT("position"), Index);
    return Result;
}

bool FWyBridgeTaskQueue::TryBeginExecution(uint64 Session, const FString& Op, const TSharedPtr<FJsonObject>& Request,
                                           bool bIdentified)
{
    FString Id;
    const bool bTagged = Request->HasField(TEXT("taskId"));
    bool bUserSync = false;
    Request->TryGetBoolField(TEXT("userSync"), bUserSync);
    if (!bTagged && !bUserSync && Op != TEXT("write") && Op != TEXT("collapseHulls") && Op != TEXT("hulls"))
        return true;
    FScopeLock Lock(&Mutex);
    if (!bTagged)
    {
        if (bIdentified || !Entries.IsEmpty())
            return false;
        // The old protocol performs a single request without explicit begin/end.
        Entries.Add({Session, FString(), true});
        return true;
    }
    return Request->TryGetStringField(TEXT("taskId"), Id) && !Entries.IsEmpty() && Entries[0].bRunning &&
           Entries[0].Session == Session && Entries[0].TaskId == Id;
}

void FWyBridgeTaskQueue::EndExecution(uint64 Session)
{
    FScopeLock Lock(&Mutex);
    if (!Entries.IsEmpty() && Entries[0].Session == Session && Entries[0].TaskId.IsEmpty())
        Entries.RemoveAt(0);
}

void FWyBridgeTaskQueue::RemoveSession(uint64 Session)
{
    FScopeLock Lock(&Mutex);
    Entries.RemoveAll([Session](const FEntry& E) { return E.Session == Session; });
}
