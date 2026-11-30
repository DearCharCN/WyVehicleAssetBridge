#include "Modules/ModuleManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "IPAddress.h"
#include "Misc/App.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "SocketSubsystem.h"
#include "Sockets.h"
#include "BridgeAssets.h"
#include "BridgeItemCache.h"
#include "SVehicleTexturePanel.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "ToolMenus.h"
#include "Widgets/SWindow.h"

DEFINE_LOG_CATEGORY_STATIC(LogWyVehicleBridge, Log, All);

namespace
{
using FObject = TSharedPtr<FJsonObject>;
constexpr int32 DefaultPort = 51976;
constexpr int32 MaxFrame = 256 * 1024 * 1024;
constexpr int32 TickBudget = 4 * 1024 * 1024;

FText VehicleToolsTitle()
{
    return NSLOCTEXT("WyVehicleAssetBridge", "VehicleToolsTitle", "望月载具工具");
}

FObject Reply(const FString& Error = {})
{
    FObject Result = MakeShared<FJsonObject>();
    Result->SetBoolField(TEXT("ok"), Error.IsEmpty());
    if (!Error.IsEmpty())
        Result->SetStringField(TEXT("error"), Error);
    return Result;
}

FString Encode(const FObject& Object)
{
    FString Json;
    auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json);
    FJsonSerializer::Serialize(Object.ToSharedRef(), Writer);
    return Json;
}

bool VehiclePath(const FObject& Request, FString& PackagePath)
{
    const FObject* Fields = nullptr;
    FString Type, Name, Variant;
    if (!Request->TryGetObjectField(TEXT("vehicle"), Fields) || !(*Fields)->TryGetStringField(TEXT("type"), Type) ||
        !(*Fields)->TryGetStringField(TEXT("name"), Name) || !(*Fields)->TryGetStringField(TEXT("variant"), Variant))
        return false;
    for (const FString* Field : {&Type, &Name, &Variant})
    {
        if (Field->IsEmpty() || Field->Len() > 128 || Field->Contains(TEXT("/")) || Field->Contains(TEXT("\\")) ||
            Field->TrimStartAndEnd() != *Field)
            return false;
    }
    PackagePath = FString::Printf(TEXT("/Game/Vehicle/%s/%s/%s_%s"), *Type, *Name, *Name, *Variant);
    return FPackageName::IsValidLongPackageName(PackagePath);
}

void ActivateEditor()
{
    if (IsRunningCommandlet() || FApp::IsUnattended() || !FApp::CanEverRender() || !FSlateApplication::IsInitialized())
        return;
    auto& Slate = FSlateApplication::Get();
    const auto Root = FGlobalTabmanager::Get()->GetRootWindow();
    if (!Root || !Root->IsVisible() || Slate.GetNumExternalModalWindowsActive() > 0)
        return;
    auto Target = Slate.GetActiveModalWindow();
    if (!Target)
    {
        Target = Slate.GetActiveTopLevelRegularWindow();
        if (!Target || !Target->IsVisible())
            Target = Root;
    }
    if (Root->IsWindowMinimized())
        Root->Restore();
    if (!Target->IsVisible())
        return;
    if (Target->IsWindowMinimized())
        Target->Restore();
    // BringToFront only activates a regular window within the application.
    Target->HACK_ForceToFront();
}

FObject Hello()
{
    FObject Result = Reply();
    Result->SetStringField(TEXT("service"), TEXT("WyVehicleAssetBridge"));
    Result->SetNumberField(TEXT("protocol"), 1);
    Result->SetBoolField(TEXT("itemSync"), true);
    Result->SetBoolField(TEXT("hullItemSync"), true);
    Result->SetBoolField(TEXT("meshMaterialSlots"), true);
    Result->SetBoolField(TEXT("vehicleMaterialNames"), true);
    Result->SetStringField(TEXT("project"), FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()));
    TArray<FString> Names;
    IFileManager::Get().FindFiles(Names, *(FPaths::ProjectContentDir() / TEXT("Vehicle/*")), false, true);
    TArray<FString> SubPaths;
    FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"))
        .Get()
        .GetSubPaths(TEXT("/Game/Vehicle"), SubPaths, false);
    for (const FString& Path : SubPaths)
        Names.AddUnique(FPaths::GetCleanFilename(Path));
    Names.RemoveAll([](const FString& Name) { return Name.Equals(TEXT("CommonVH"), ESearchCase::IgnoreCase); });
    Names.Sort();
    TArray<TSharedPtr<FJsonValue>> Types;
    for (const FString& Name : Names)
        Types.Add(MakeShared<FJsonValueString>(Name));
    Result->SetArrayField(TEXT("types"), Types);
    return Result;
}

bool VehicleFolderAvailable(const FString& Path)
{
    const auto IsInput = [](const FString& Asset, const FString& Base)
    {
        return FPaths::IsUnderDirectory(Asset, Base / TEXT("Texture")) ||
               FPaths::IsUnderDirectory(Asset, Base / TEXT("MaterialInstance"));
    };
    TArray<FAssetData> Assets;
    FAssetRegistryModule::GetRegistry().GetAssetsByPath(FName(*Path), Assets, true);
    if (Assets.ContainsByPredicate([&](const FAssetData& A) { return !IsInput(A.PackageName.ToString(), Path); }))
        return false;
    const FString Directory = FPackageName::LongPackageNameToFilename(Path);
    TArray<FString> Files;
    IFileManager::Get().FindFilesRecursive(Files, *Directory, TEXT("*.uasset"), true, false);
    return !Files.ContainsByPredicate([&](const FString& File) { return !IsInput(File, Directory); });
}

FObject Read(const FObject& Request, const FString& Path, bool Incremental = false)
{
    FScopedSlowTask Progress(4.f, NSLOCTEXT("WyVehicleAssetBridge", "ReadSnapshot", "正在读取 UE 资源快照"));
    Progress.EnterProgressFrame(3.f);
    FObject Query = MakeShared<FJsonObject>();
    Query->SetStringField(TEXT("op"), TEXT("read"));
    Query->SetObjectField(TEXT("vehicle"), Request->GetObjectField(TEXT("vehicle")));
    FObject Result = WyHandleAssets(Query);
    const TArray<TSharedPtr<FJsonValue>>* Items;
    if (!Result.IsValid() || !Result->TryGetArrayField(TEXT("items"), Items))
        return Result;
    Progress.EnterProgressFrame(1.f, NSLOCTEXT("WyVehicleAssetBridge", "CompareSnapshot", "正在计算 UE 资源指纹"));
    FScopedSlowTask Revisions(Items->Num() + 1.f);
    for (const auto& Value : *Items)
    {
        Revisions.EnterProgressFrame(1.f);
        FObject Item = Value->AsObject();
        if (!Item.IsValid())
            return Reply(TEXT("无效的 UE 资源快照"));
        if (Incremental)
        {
            Item->SetStringField(TEXT("revision"), FWyItemCache::CalculateRevision(Item));
            continue;
        }
        // Token represents this editor snapshot; compare it again in the same
        // game-thread dispatch that performs the write.
        Item->RemoveField(TEXT("hullSourceRevisions"));
        const FString Snapshot = Encode(Item);
        const FTCHARToUTF8 Bytes(*Snapshot);
        Item->SetStringField(TEXT("revision"), FMD5::HashBytes(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length()));
    }
    Revisions.EnterProgressFrame(1.f);
    Result->SetBoolField(TEXT("empty"), Items->IsEmpty() && VehicleFolderAvailable(Path));
    return Result;
}

FText RequestProgressTitle(const FObject& Request, const FString& Op)
{
    if (Op == TEXT("read") || Op == TEXT("readItems"))
    {
        bool Quiet = false;
        if (Request->TryGetBoolField(TEXT("quiet"), Quiet) && Quiet)
            return {};
        return NSLOCTEXT("WyVehicleAssetBridge", "ReadForMax", "正在读取 UE 载具资源并返回 Max");
    }
    if (Op == TEXT("write"))
    {
        bool bFirstCreate = false;
        Request->TryGetBoolField(TEXT("createVehicleBlueprints"), bFirstCreate);
        return bFirstCreate ? NSLOCTEXT("WyVehicleAssetBridge", "FirstCreate", "正在首次创建载具资源")
                            : NSLOCTEXT("WyVehicleAssetBridge", "WriteFromMax", "正在将 Max 载具资源同步到 UE");
    }
    if (Op == TEXT("hulls"))
        return NSLOCTEXT("WyVehicleAssetBridge", "BuildBodyHulls", "正在构建车身凸包");
    return FText::GetEmpty();
}

using FValues = TArray<TSharedPtr<FJsonValue>>;

FObject ReadSelected(const FObject& Request, const TSet<FString>& Ids)
{
    FWyAssetReadScope Scope;
    Scope.ItemIds = Ids;
    FObject Result = WyReadVehicleItems(Request, Scope);
    const FValues* Items;
    if (!Result || !Result->TryGetArrayField(TEXT("items"), Items))
        return Result;
    TSet<FString> Missing = Ids;
    for (const auto& Value : *Items)
    {
        const auto& Item = Value->AsObject();
        if (!Missing.Remove(Item->GetStringField(TEXT("id"))))
            return Reply(TEXT("按项读取返回了未请求或重复的资源"));
        Item->SetStringField(TEXT("revision"), FWyItemCache::CalculateRevision(Item));
    }
    FValues Removed;
    for (const FString& Id : Missing)
        Removed.Add(MakeShared<FJsonValueString>(Id));
    Result->SetArrayField(TEXT("removed"), MoveTemp(Removed));
    Result->RemoveField(TEXT("empty"));
    return Result;
}

FObject Dispatch(const FObject& Request, const FString& Op, TUniquePtr<FWyItemCache>& Cache)
{
    FString Path;
    if (Op == TEXT("hello"))
        return Hello();
    if (Op == TEXT("hulls"))
        return WyHandleAssets(Request);
    if (!VehiclePath(Request, Path))
        return Reply(TEXT("载具类型、名称或变体不是有效的 UE 路径段"));
    if (Op == TEXT("validate"))
        return Reply();
    bool Incremental = false;
    Request->TryGetBoolField(TEXT("incremental"), Incremental);
    if (Op == TEXT("read"))
    {
        auto Result = Read(Request, Path, Incremental);
        const FValues* Items;
        if (Incremental && Result && Result->TryGetArrayField(TEXT("items"), Items))
        {
            Cache = MakeUnique<FWyItemCache>();
            Cache->Seed(Request->GetObjectField(TEXT("vehicle")), Path, *Items);
            Result->SetStringField(TEXT("cursor"), Cache->GetCursor());
        }
        return Result;
    }
    if (Op == TEXT("changes"))
    {
        FString Cursor;
        if (!Cache || !Cache->Matches(Path) || !Request->TryGetStringField(TEXT("cursor"), Cursor))
        {
            auto Reset = Reply();
            Reset->SetBoolField(TEXT("reset"), true);
            return Reset;
        }
        bool Diagnostics = false;
        Request->TryGetBoolField(TEXT("diagnostics"), Diagnostics);
        auto Result = Cache->Poll(Cursor, Diagnostics);
        const FValues* Removed;
        if (Result->TryGetArrayField(TEXT("removed"), Removed) && !Removed->IsEmpty())
            Result->SetBoolField(TEXT("empty"), Cache->IsEmpty() && VehicleFolderAvailable(Path));
        return Result;
    }
    if (Op == TEXT("readItems"))
    {
        const FValues* Values;
        if (!Cache || !Cache->Matches(Path) || !Request->TryGetArrayField(TEXT("ids"), Values) ||
            Values->IsEmpty() || Values->Num() > 4096)
            return Reply(TEXT("请先重新比对车辆并选择有效的资源范围"));
        TSet<FString> Ids;
        for (const auto& V : *Values)
        {
            FString Id;
            if (!V->TryGetString(Id) || Id.IsEmpty() || Ids.Contains(Id))
                return Reply(TEXT("无效或重复的资源范围"));
            Ids.Add(Id);
        }
        auto Result = ReadSelected(Request, Ids);
        const FValues* Items;
        if (Result && Result->TryGetArrayField(TEXT("items"), Items))
            Cache->Record(Ids, *Items);
        return Result;
    }
    if (Op != TEXT("write"))
        return Reply(TEXT("未知操作"));

    const FObject* Expected;
    const TArray<TSharedPtr<FJsonValue>>* Changes;
    if (!Request->TryGetObjectField(TEXT("expected"), Expected) || !Request->TryGetArrayField(TEXT("items"), Changes) ||
        Changes->IsEmpty())
        return Reply(TEXT("写入前必须提供所选资源的比对版本"));
    FScopedSlowTask Sync(5.f);
    Sync.EnterProgressFrame(1.f, NSLOCTEXT("WyVehicleAssetBridge", "CheckTarget", "正在核对目标资源版本"));
    const double Start = FPlatformTime::Seconds();
    bool CreateBlueprints = false;
    if (Request->HasField(TEXT("createVehicleBlueprints")) && !Request->TryGetBoolField(TEXT("createVehicleBlueprints"), CreateBlueprints))
        return Reply(TEXT("首次创建标记无效"));
    if (Incremental && (!Cache || !Cache->Matches(Path)))
        return Reply(TEXT("连接或车辆已变更，请重新比对"));
    TSet<FString> Selected, Check;
    TSet<FName> HullNames;
    for (const auto& Change : *Changes)
    {
        const FObject* Item;
        FString Id, Kind, Before;
        if (!Change->TryGetObject(Item) || !(*Item)->TryGetStringField(TEXT("id"), Id) ||
            !(*Item)->TryGetStringField(TEXT("kind"), Kind) || Selected.Contains(Id) || !(*Expected)->TryGetStringField(Id, Before))
            return Reply(TEXT("写入项缺少版本或重复"));
        Selected.Add(Id);
        Check.Add(Id);
        if (Kind == TEXT("physicsHull"))
        {
            FString Name;
            if (!Incremental || CreateBlueprints || !(*Item)->TryGetStringField(TEXT("name"), Name) ||
                Name.Len() >= NAME_SIZE || Name.IsEmpty() || !Id.Equals(WyHullPrefix + Name, ESearchCase::CaseSensitive) ||
                FName(*Name).IsNone() || HullNames.Contains(FName(*Name)))
                return Reply(TEXT("凸包单项同步需要唯一且有效的名称。"));
            HullNames.Add(FName(*Name));
        }
        if (Incremental && (Kind == TEXT("skeletalPart") || Kind == TEXT("physics") || Kind == TEXT("physicsHull")))
            Check.Add(TEXT("Root"));
    }
    if (!HullNames.IsEmpty() && Selected.Contains(TEXT("BodyCollider")))
        return Reply(TEXT("同一次写入不能同时指定 BodyCollider 整组和单个凸包。"));
    FObject Current = Incremental && !CreateBlueprints ? ReadSelected(Request, Check) : Read(Request, Path, Incremental);
    const FValues* Items;
    if (!Current || !Current->TryGetArrayField(TEXT("items"), Items))
        return Current;
    if (CreateBlueprints && !Current->GetBoolField(TEXT("empty")))
        return Reply(TEXT("目标车辆目录已有其他资源，请重新比对。首次创建允许预先放入 Texture 和 MaterialInstance 资源。"));
    TMap<FString, FString> Revisions;
    for (const auto& Value : *Items)
    {
        const FObject Item = Value->AsObject();
        bool bUnmatched = false;
        if (WyIsHullId(Item->GetStringField(TEXT("id"))) &&
            Item->TryGetBoolField(TEXT("unmatched"), bUnmatched) && bUnmatched)
            return Reply(Item->GetStringField(TEXT("reason")));
        Revisions.Add(Item->GetStringField(TEXT("id")), Item->GetStringField(TEXT("revision")));
    }
    for (const auto& Id : Check)
    {
        FString Before;
        if (!(*Expected)->TryGetStringField(Id, Before) || Revisions.FindRef(Id) != Before)
            return Reply(FString::Printf(TEXT("UE 数据在比对后已改变或缺少依赖版本，请重新比对：%s"), *Id));
    }
    Sync.EnterProgressFrame(4.f);
    const double Checked = FPlatformTime::Seconds();
    FObject Written;
    {
        FWyCacheWriteScope Scope(Path, Selected);
        Written = WyHandleAssets(Request);
    }
    if (!Incremental || !Written || !Written->GetBoolField(TEXT("ok")))
        return Written;
    const double Built = FPlatformTime::Seconds();
    TSet<FString> After = Selected;
    if (Check.Contains(TEXT("Root")) && !Revisions.Contains(TEXT("Root")))
        After.Add(TEXT("Root"));
    TArray<FString> Touched;
    Written->TryGetStringArrayField(TEXT("touchedPackages"), Touched);
    TSet<FString> Review = Cache->SharedReviewPackages(Touched);
    if (Selected.Contains(TEXT("Root")))
    {
        After.Add(TEXT("BodyCollider"));
        Review.Add(Path / TEXT("SkeletalMesh") /
            (TEXT("SK_") + Request->GetObjectField(TEXT("vehicle"))->GetStringField(TEXT("name"))));
    }
    // A shared slot or reference pose can affect additional parts in the same asset.
    // Read only those packages and include siblings in the reply only if their version changed.
    for (const FString& Package : Review)
        After.Append(Cache->IdsForPackage(Package));
    FObject Result = ReadSelected(Request, After);
    if (Result && Result->TryGetArrayField(TEXT("items"), Items))
    {
        FValues Delivered, Removed;
        TSet<FString> Missing = After, Acknowledged;
        for (const auto& V : *Items)
        {
            const auto& Item = V->AsObject();
            const auto Id = Item->GetStringField(TEXT("id"));
            Missing.Remove(Id);
            if (Selected.Contains(Id) || Cache->RevisionOf(Id) != Item->GetStringField(TEXT("revision")))
            {
                Acknowledged.Add(Id);
                Delivered.Add(V);
            }
        }
        for (const auto& Id : Missing)
            if (Selected.Contains(Id) || !Cache->RevisionOf(Id).IsEmpty())
            {
                Acknowledged.Add(Id);
                Removed.Add(MakeShared<FJsonValueString>(Id));
            }
        FString KnownParent;
        if (!HullNames.IsEmpty() && !Acknowledged.Contains(TEXT("BodyCollider")) &&
            (*Expected)->TryGetStringField(TEXT("BodyCollider"), KnownParent))
        {
            const FString NewParent = Cache->RecordHullWrite(KnownParent, Delivered);
            if (!NewParent.IsEmpty()) Result->SetStringField(TEXT("bodyColliderRevision"), NewParent);
        }
        Cache->Record(Acknowledged, Delivered);
        Result->SetArrayField(TEXT("items"), MoveTemp(Delivered));
        Result->SetArrayField(TEXT("removed"), MoveTemp(Removed));
        Result->SetBoolField(TEXT("empty"), false);
        UE_LOG(LogWyVehicleBridge, Verbose, TEXT("Scoped write items=%d checked=%d readback=%d preflight=%.4fs build=%.4fs readback=%.4fs"),
            Selected.Num(), Check.Num(), After.Num(), Checked - Start, Built - Checked, FPlatformTime::Seconds() - Built);
    }
    return Result;
}

TArray<uint8> EncodeFrame(const FObject& Result)
{
    const FString Json = Encode(Result);
    FTCHARToUTF8 Data(*Json);
    if (Data.Length() > MaxFrame)
        return EncodeFrame(Reply(TEXT("资源快照超过单次传输上限")));
    const uint32 Size = Data.Length();
    TArray<uint8> Frame;
    Frame.SetNumUninitialized(Size + 4);
    for (int32 I = 0; I < 4; ++I)
        Frame[I] = uint8(Size >> (24 - 8 * I));
    FMemory::Memcpy(Frame.GetData() + 4, Data.Get(), Size);
    return Frame;
}

struct FPeer
{
    FSocket* Socket = nullptr;
    TUniquePtr<FWyItemCache> Cache;
    TArray<uint8> Input, Output;
    TFuture<TArray<uint8>> Encoding;
    int32 FrameBytes = 0, Sent = 0;
    double LastIO = FPlatformTime::Seconds();
    bool HasRequest = false;
    void Respond()
    {
        FObject Request, Result;
        FString Op;
        // A large mesh payload can spend noticeable time in JSON decoding before its op is known.
        // Keep one dialog for the request, including the optimistic read and response encoding.
        TOptional<FScopedSlowTask> Progress;
        if (FrameBytes >= TickBudget)
        {
            Progress.Emplace(10.f, NSLOCTEXT("WyVehicleAssetBridge", "DecodeRequest", "正在解析 Max 发来的数据"));
            Progress->MakeDialog(false, true);
            Progress->EnterProgressFrame(1.f);
        }
        FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Input.GetData() + 4), FrameBytes);
        auto Reader = TJsonReaderFactory<>::Create(FString(Text.Length(), Text.Get()));
        if (FJsonSerializer::Deserialize(Reader, Request) && Request.IsValid())
        {
            if (Request->TryGetStringField(TEXT("op"), Op))
            {
                bool bUserSync = false;
                if (Request->TryGetBoolField(TEXT("userSync"), bUserSync) && bUserSync &&
                    (Op == TEXT("write") || Op == TEXT("readItems") || Op == TEXT("read")))
                    ActivateEditor();
                const FText Title = RequestProgressTitle(Request, Op);
                if (!Title.IsEmpty() && !Progress.IsSet())
                {
                    Progress.Emplace(9.f, Title);
                    Progress->MakeDialog(false, true);
                }
                if (Progress.IsSet())
                    Progress->EnterProgressFrame(8.f, Title);
                Result = Dispatch(Request, Op, Cache);
            }
            else
                Result = Reply(TEXT("缺少操作名称"));
        }
        if (!Result.IsValid())
            Result = Reply(TEXT("无效的桥接请求或响应"));
        if (Progress.IsSet())
            Progress->EnterProgressFrame(1.f, NSLOCTEXT("WyVehicleAssetBridge", "PrepareMaxReply", "正在打包返回 Max 的数据"));
        const FValues* Deltas;
        if (Op == TEXT("changes") && Result->TryGetArrayField(TEXT("items"), Deltas) && !Deltas->IsEmpty())
            Encoding = Async(EAsyncExecution::ThreadPool, [Snapshot = MoveTemp(Result)] { return EncodeFrame(Snapshot); });
        else
            Output = EncodeFrame(Result);
        Input.Empty();
        FrameBytes = 0;
        Sent = 0;
        LastIO = FPlatformTime::Seconds();
        HasRequest = true;
        if (Progress.IsSet())
            Progress->EnterProgressFrame(0.f, NSLOCTEXT("WyVehicleAssetBridge", "MaxReplyReady", "已准备好返回 Max 的数据"));
    }
    bool Pump(ISocketSubsystem& Subsystem)
    {
        if (Encoding.IsValid())
        {
            if (!Encoding.IsReady())
                return true;
            Output = Encoding.Consume();
            LastIO = FPlatformTime::Seconds();
        }
        if ((!HasRequest || !Input.IsEmpty() || !Output.IsEmpty()) && FPlatformTime::Seconds() - LastIO > 300)
            return false;
        if (!Output.IsEmpty())
        {
            int32 Count = 0;
            if (!Socket->Send(Output.GetData() + Sent, FMath::Min(TickBudget, Output.Num() - Sent), Count))
                return Subsystem.GetLastErrorCode() == SE_EWOULDBLOCK;
            if (Count > 0)
            {
                Sent += Count;
                LastIO = FPlatformTime::Seconds();
            }
            if (Sent == Output.Num())
            {
                Output.Empty();
                Sent = 0;
            }
            return true;
        }
        int32 Budget = TickBudget;
        while (Budget > 0)
        {
            int32 Wanted = FrameBytes == 0 ? 4 : FrameBytes + 4;
            int32 Old = Input.Num(), Count = 0;
            int32 Amount = FMath::Min3(Wanted - Old, Budget, 65536);
            Input.AddUninitialized(Amount);
            bool Success = Socket->Recv(Input.GetData() + Old, Amount, Count);
            Input.SetNum(Old + FMath::Max(0, Count), EAllowShrinking::No);
            // UE stream Recv reports would-block as success with zero bytes.
            if (!Success)
                return false;
            if (Count == 0)
                return true;
            Budget -= Count;
            LastIO = FPlatformTime::Seconds();
            if (Input.Num() < Wanted)
                continue;
            if (FrameBytes)
            {
                Respond();
                break;
            }
            const uint32 Length =
                (uint32(Input[0]) << 24) | (uint32(Input[1]) << 16) | (uint32(Input[2]) << 8) | uint32(Input[3]);
            if (!Length || Length > MaxFrame)
                return false;
            FrameBytes = int32(Length);
        }
        return true;
    }
};
} // namespace

class FWyVehicleAssetBridgeModule final : public IModuleInterface
{
    ISocketSubsystem* Subsystem = nullptr;
    FSocket* Listener = nullptr;
    TArray<FPeer> Peers;
    FTSTicker::FDelegateHandle Ticker;
    bool bRegisteredEditorTools = false;
    TWeakPtr<SWindow> ToolsWindow;

    void OpenVehicleTools()
    {
        if (const TSharedPtr<SWindow> Existing = ToolsWindow.Pin())
        {
            if (Existing->IsWindowMinimized())
                Existing->Restore();
            Existing->BringToFront();
            return;
        }
        const TSharedRef<SWindow> Window = SNew(SWindow)
            .Title(VehicleToolsTitle())
            .ClientSize(FVector2D(1000, 600))
            .SupportsMinimize(true)
            .SupportsMaximize(true)
            [ SNew(SWyVehicleTexturePanel) ];
        ToolsWindow = Window;
        if (const TSharedPtr<SWindow> Parent = FGlobalTabmanager::Get()->GetRootWindow())
            FSlateApplication::Get().AddWindowAsNativeChild(Window, Parent.ToSharedRef());
        else
            FSlateApplication::Get().AddWindow(Window);
    }

    void RegisterToolsMenu()
    {
        FToolMenuOwnerScoped Owner(this);
        UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Tools");
        ToolsMenu->FindOrAddSection("WyVehicleTools").AddMenuEntry(
            "WyVehicleAssetBridge.OpenVehicleTools", VehicleToolsTitle(),
            NSLOCTEXT("WyVehicleAssetBridge", "OpenVehicleToolsTip", "打开当前载具的编辑工具"),
            FSlateIcon(), FUIAction(FExecuteAction::CreateRaw(this, &FWyVehicleAssetBridgeModule::OpenVehicleTools)));
    }
    void Close(FSocket*& Socket)
    {
        if (Socket)
        {
            Socket->Close();
            Subsystem->DestroySocket(Socket);
            Socket = nullptr;
        }
    }
    bool Tick(float)
    {
        bool Pending = false;
        if (Listener->HasPendingConnection(Pending) && Pending)
        {
            FSocket* Socket = Listener->Accept(TEXT("WyVehicleAssetBridge client"));
            if (Socket && Peers.Num() < 4 && Socket->SetNonBlocking(true))
            {
                Socket->SetNoDelay(true);
                Peers.AddDefaulted_GetRef().Socket = Socket;
            }
            else
                Close(Socket);
        }
        for (int32 I = Peers.Num() - 1; I >= 0; --I)
        {
            if (Peers[I].Cache)
                Peers[I].Cache->Tick(FPlatformTime::Seconds() + 0.002);
            if (!Peers[I].Pump(*Subsystem))
            {
                Close(Peers[I].Socket);
                Peers.RemoveAtSwap(I);
            }
        }
        return true;
    }

  public:
    void StartupModule() override
    {
        if (!GIsEditor || (IsRunningCommandlet() && !FParse::Param(FCommandLine::Get(), TEXT("WyBridgeServe"))))
            return;
        if (!IsRunningCommandlet() && FSlateApplication::IsInitialized())
        {
            UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FWyVehicleAssetBridgeModule::RegisterToolsMenu));
            bRegisteredEditorTools = true;
        }
        int32 Port = DefaultPort;
        FParse::Value(FCommandLine::Get(), TEXT("WyVehicleBridgePort="), Port);
        Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
        if (!Subsystem || Port < 1 || Port > 65535)
            return;
        auto Local = Subsystem->CreateInternetAddr();
        bool Valid = false;
        Local->SetIp(TEXT("127.0.0.1"), Valid);
        Local->SetPort(Port);
        Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("WyVehicleAssetBridge"), Local->GetProtocolType());
        if (!Listener || !Valid || !Listener->SetNonBlocking(true) || !Listener->Bind(*Local) || !Listener->Listen(4))
        {
            Close(Listener);
            UE_LOG(LogWyVehicleBridge, Error, TEXT("Cannot listen on 127.0.0.1:%d"), Port);
            return;
        }
        Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FWyVehicleAssetBridgeModule::Tick));
        UE_LOG(LogWyVehicleBridge, Display, TEXT("Vehicle bridge listening on 127.0.0.1:%d"), Port);
    }
    void ShutdownModule() override
    {
        if (bRegisteredEditorTools)
        {
            UToolMenus::UnRegisterStartupCallback(this);
            UToolMenus::UnregisterOwner(this);
            if (const TSharedPtr<SWindow> Window = ToolsWindow.Pin(); Window && FSlateApplication::IsInitialized())
                FSlateApplication::Get().DestroyWindowImmediately(Window.ToSharedRef());
        }
        if (Ticker.IsValid())
            FTSTicker::GetCoreTicker().RemoveTicker(Ticker);
        for (FPeer& Peer : Peers)
        {
            Close(Peer.Socket);
            if (Peer.Encoding.IsValid()) Peer.Encoding.Wait();
        }
        Peers.Empty();
        FWyItemCache::FinishBackgroundWork();
        Close(Listener);
    }
};
IMPLEMENT_MODULE(FWyVehicleAssetBridgeModule, WyVehicleAssetBridge)
