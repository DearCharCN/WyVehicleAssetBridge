// Copyright Guangzhou Shiyue Game Technology Co., Ltd. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "BridgeVehicleBlueprint.h"
#include "BlueprintEditor.h"
#include "BlueprintEditorContext.h"
#include "BlueprintEditorSettings.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "Framework/Docking/TabManager.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/Paths.h"
#include "ToolMenus.h"
#include "UObject/UObjectHash.h"
#include "Widgets/Docking/SDockTab.h"

namespace
{
// Use a read-only context. Previewing must not require an editable asset.
class FWyVehicleMenuTestEditor final : public FBlueprintEditor
{
public:
    explicit FWyVehicleMenuTestEditor(UBlueprint* Blueprint)
    {
        AddEditingObject(Blueprint);
        // The base destructor writes this preference back to the settings.
        bHideUnrelatedNodes = GetDefault<UBlueprintEditorSettings>()->bHideUnrelatedNodes;
    }

    virtual EAssetOpenMethod GetOpenMethod() const override { return EAssetOpenMethod::View; }
};

// Other toolbar callbacks may require fully initialized asset editor windows.
UToolMenu* BuildVehicleTestToolbar(const UToolMenu& RegisteredToolbar, const FToolMenuContext& Context)
{
    UToolMenu* Source = NewObject<UToolMenu>();
    Source->AddSection(TEXT("Debugging"));
    Source->AddSection(TEXT("Settings"));
    for (const FToolMenuSection& Section : RegisteredToolbar.Sections)
    {
        if (Section.Name == TEXT("WyVehicleWheelTools") || Section.Name == TEXT("WYPreview.vehicle-preview"))
            Source->Sections.Add(Section);
    }
    UToolMenu* Toolbar = NewObject<UToolMenu>();
    Toolbar->MenuType = EMultiBoxType::ToolBar;
    Toolbar->Context = Context;
    UToolMenus::Get()->AssembleMenuHierarchy(Toolbar, {Source});
    return Toolbar;
}

int32 CountVehicleEntries(const UToolMenu* Menu, FName Name)
{
    int32 Count = 0;
    if (Menu)
        for (const FToolMenuSection& Section : Menu->Sections)
            for (const FToolMenuEntry& Entry : Section.Blocks)
                if (Entry.Name == Name)
                    ++Count;
    return Count;
}

TArray<TWeakObjectPtr<AActor>> PreviewInstances(UClass* VehicleClass)
{
    TArray<UObject*> Objects;
    GetObjectsOfClass(VehicleClass, Objects, false, RF_ClassDefaultObject | RF_ArchetypeObject);
    TArray<TWeakObjectPtr<AActor>> Instances;
    for (UObject* Object : Objects)
    {
        AActor* Vehicle = Cast<AActor>(Object);
        if (IsValid(Vehicle) && Vehicle->HasAnyFlags(RF_Transient) && Vehicle->GetWorld() &&
            Vehicle->GetWorld()->WorldType == EWorldType::EditorPreview)
            Instances.Add(Vehicle);
    }
    return Instances;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWyVehiclePreviewMenuTest, "WyVehicleAssetBridge.VehiclePreview.Menu",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWyVehiclePreviewMenuTest::RunTest(const FString& Parameters)
{
    UToolMenus* Menus = UToolMenus::Get();
    const FName MenuName(TEXT("WyVehicleAssetBridge.WheelParts"));
    const FName PreviewEntry(TEXT("WYPreview.vehicle-preview.Open"));
    UClass* VehicleClass = WyVehicleParentClass();
    if (!TestTrue(TEXT("载具工具菜单已注册"), Menus->IsMenuRegistered(MenuName)) ||
        !TestNotNull(TEXT("已加载望月车辆父类"), VehicleClass))
        return false;

    UBlueprint* Blueprint = NewObject<UBlueprint>(GetTransientPackage(), NAME_None, RF_Transient);
    const TSharedRef<FWyVehicleMenuTestEditor> Editor = MakeShared<FWyVehicleMenuTestEditor>(Blueprint);
    UBlueprintEditorToolMenuContext* EditorContext = NewObject<UBlueprintEditorToolMenuContext>();
    EditorContext->BlueprintEditor = Editor;
    const FToolMenuContext Context(EditorContext);
    for (const FName ToolbarName : {FName(TEXT("AssetEditor.BlueprintEditor.ToolBar.GraphName")),
                                   FName(TEXT("AssetEditor.BlueprintEditor.ToolBar.DefaultsName"))})
    {
        const UToolMenu* Definition = Menus->FindMenu(ToolbarName);
        if (!TestNotNull(ToolbarName.ToString(), Definition))
            return false;
        Blueprint->ParentClass = VehicleClass;
        const UToolMenu* Toolbar = BuildVehicleTestToolbar(*Definition, Context);
        TestEqual(TEXT("车辆蓝图只有一个载具菜单"), CountVehicleEntries(Toolbar, TEXT("WyVehicleWheelParts")), 1);
        TestEqual(TEXT("没有额外的预览下拉菜单"), CountVehicleEntries(Toolbar, TEXT("WYPreview.vehicle-preview.Dropdown")), 0);
        TestEqual(TEXT("载具菜单只有一个预览入口"), CountVehicleEntries(Menus->GenerateMenu(MenuName, Context), PreviewEntry), 1);

        Blueprint->ParentClass = AActor::StaticClass();
        TestEqual(TEXT("普通蓝图没有载具菜单"),
            CountVehicleEntries(BuildVehicleTestToolbar(*Definition, Context), TEXT("WyVehicleWheelParts")), 0);
        TestEqual(TEXT("普通蓝图没有预览入口"), CountVehicleEntries(Menus->GenerateMenu(MenuName, Context), PreviewEntry), 0);
    }

    if (HasAnyErrors() || !FApp::IsUnattended() || !FParse::Param(FCommandLine::Get(), TEXT("WYPreviewIsolatedTest")))
        return !HasAnyErrors();

    // Only the isolated project run may open a real tab and change its vehicle.
    const FName TabName(TEXT("WYWebEditor.vehicle-preview"));
    if (!TestTrue(TEXT("工程已提供预览窗口"), FGlobalTabmanager::Get()->HasTabSpawner(TabName)) ||
        !TestNotNull(TEXT("工程已提供打开窗口命令"), IConsoleManager::Get().FindConsoleObject(TEXT("WYWebEditor.Open"))))
        return false;
    UBlueprint* Asset = LoadObject<UBlueprint>(nullptr,
        TEXT("/Game/Vehicle/SportsCar/SportsCar106/SportsCar106_Base/Blueprint/BP_SportsCar106.BP_SportsCar106"));
    if (!TestTrue(TEXT("测试车蓝图已编译"), WyIsVehicleBlueprint(Asset) && Asset->GeneratedClass != nullptr))
        return false;

    const TSharedRef<FWyVehicleMenuTestEditor> RealEditor = MakeShared<FWyVehicleMenuTestEditor>(Asset);
    UBlueprintEditorToolMenuContext* AssetContext = NewObject<UBlueprintEditorToolMenuContext>();
    AssetContext->BlueprintEditor = RealEditor;
    const FToolMenuContext RealContext(AssetContext);
    UToolMenu* Menu = Menus->GenerateMenu(MenuName, RealContext);
    if (!TestEqual(TEXT("当前车的预览入口唯一"), CountVehicleEntries(Menu, PreviewEntry), 1))
        return false;

    const FTabId TabId(TabName);
    const TWeakObjectPtr<UClass> Target = Asset->GeneratedClass.Get();
    const auto Before = PreviewInstances(Target.Get());
    FToolMenuSection* Section = Menu->FindSection(TEXT("Preview"));
    FToolMenuEntry* Entry = Section ? Section->FindEntry(PreviewEntry) : nullptr;
    if (!TestTrue(TEXT("执行预览菜单"), Entry && Entry->TryExecuteToolUIAction(RealContext)))
        return false;
    const TSharedPtr<SDockTab> Tab = FGlobalTabmanager::Get()->FindExistingLiveTab(TabId);
    if (!TestTrue(TEXT("预览页签已打开"), Tab.IsValid()))
        return false;

    ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Target, Before, Start = FPlatformTime::Seconds()] {
        if (Target.IsValid())
        {
            for (const auto& Instance : PreviewInstances(Target.Get()))
            {
                if (!Before.Contains(Instance))
                {
                    AddInfo(TEXT("已通过蓝图菜单在临时预览世界创建 BP_SportsCar106"));
                    return true;
                }
            }
        }
        if (FPlatformTime::Seconds() - Start < 30)
            return false;
        AddError(TEXT("预览器未创建当前蓝图的临时实例"));
        return true;
    }));
    if (FParse::Param(FCommandLine::Get(), TEXT("WYPreviewKeepOpen")))
    {
        const FString Stop = FPaths::ProjectSavedDir() / TEXT("VehiclePreviewLayoutQA/webqa.stop");
        ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([Stop, Start = FPlatformTime::Seconds()] {
            return IFileManager::Get().FileExists(*Stop) || FPlatformTime::Seconds() - Start >= 180;
        }));
    }
    else
    {
        ADD_LATENT_AUTOMATION_COMMAND(FDelayedFunctionLatentCommand([Tab] { Tab->RequestCloseTab(); }));
    }
    return true;
}

#endif
