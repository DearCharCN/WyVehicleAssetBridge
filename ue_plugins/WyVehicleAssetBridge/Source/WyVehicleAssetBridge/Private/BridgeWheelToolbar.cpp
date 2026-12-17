#include "BridgeWheelToolbar.h"
#include "BridgeVehicleBlueprint.h"
#include "BridgeVehicleLights.h"
#include "BridgeWheelBindings.h"
#include "BlueprintEditor.h"
#include "BlueprintEditorContext.h"
#include "Engine/Blueprint.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Notifications/NotificationManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonWriter.h"
#include "Styling/AppStyle.h"
#include "Textures/SlateIcon.h"
#include "ToolMenus.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "WyVehicleWheelToolbar"

namespace
{
const FName WheelMenuName(TEXT("WyVehicleAssetBridge.WheelParts"));

bool CanEdit(const TWeakPtr<FBlueprintEditor>& WeakEditor, const TWeakObjectPtr<UBlueprint>& Blueprint)
{
    const TSharedPtr<FBlueprintEditor> Editor = WeakEditor.Pin();
    return Blueprint.IsValid() && Editor.IsValid() && Editor->GetBlueprintObj() == Blueprint.Get()
        && Editor->GetOpenMethod() == EAssetOpenMethod::Edit && Editor->InEditingMode();
}

void AddWheelPositions(UToolMenu* Menu, EWyWheelPart Part)
{
    const UBlueprintEditorToolMenuContext* Context = Menu->FindContext<UBlueprintEditorToolMenuContext>();
    if (!Context || !Context->GetBlueprintObj())
        return;

    const TWeakObjectPtr<UBlueprint> Blueprint = Context->GetBlueprintObj();
    const TWeakPtr<FBlueprintEditor> Editor = Context->BlueprintEditor;
    const TCHAR* const Positions[] = {TEXT("FL"), TEXT("FR"), TEXT("BL"), TEXT("BR")};
    static_assert(UE_ARRAY_COUNT(Positions) == UE_ARRAY_COUNT(WyVehicleWheels));
    FToolMenuSection& Section = Menu->AddSection("Positions");
    for (int32 Index = 0; Index < UE_ARRAY_COUNT(Positions); ++Index)
    {
        // Asset lookup belongs to menu construction, outside Slate's recurring CanExecute check.
        FText Reason;
        const bool bAvailable = WyCanAddWheelPart(Blueprint.Get(), Part, Index, Reason);
        if (Reason.IsEmpty() && !CanEdit(Editor, Blueprint))
            Reason = LOCTEXT("ReadOnly", "当前蓝图处于只读或调试状态。");
        Section.AddMenuEntry(Positions[Index], FText::FromString(Positions[Index]), Reason, FSlateIcon(),
            FUIAction(FExecuteAction::CreateLambda([Editor, Blueprint, Part, Index]()
            {
                if (!CanEdit(Editor, Blueprint))
                    return;
                FText Error;
                if (!WyAddWheelPart(Blueprint.Get(), Part, Index, Error))
                    FSlateNotificationManager::Get().AddNotification(FNotificationInfo(Error));
            }), FCanExecuteAction::CreateLambda([Editor, Blueprint, bAvailable]()
            {
                return bAvailable && CanEdit(Editor, Blueprint);
            })));
    }
}

void AddHeadlightsEntry(FToolMenuSection& Section)
{
    const UBlueprintEditorToolMenuContext* Context = Section.FindContext<UBlueprintEditorToolMenuContext>();
    if (!Context || !Context->GetBlueprintObj())
        return;

    const TWeakObjectPtr<UBlueprint> Blueprint = Context->GetBlueprintObj();
    const TWeakPtr<FBlueprintEditor> Editor = Context->BlueprintEditor;
    FText Reason;
    const bool bEditable = CanEdit(Editor, Blueprint);
    const bool bAvailable = bEditable && WyCanCreateHeadlights(Blueprint.Get(), Reason);
    if (!bEditable)
        Reason = LOCTEXT("ReadOnly", "当前蓝图处于只读或调试状态。");
    else if (bAvailable && Reason.IsEmpty())
        Reason = LOCTEXT("CreateHeadlightsTip", "补齐左右前大灯、灯下光晕和骨骼插槽，保留已有组件的手调参数。");

    Section.AddMenuEntry("WyCreateHeadlights", LOCTEXT("CreateHeadlights", "创建灯光"), Reason, FSlateIcon(),
        FUIAction(FExecuteAction::CreateLambda([Editor, Blueprint]()
        {
            if (!CanEdit(Editor, Blueprint))
                return;
            FText Message;
            WyCreateHeadlights(Blueprint.Get(), Message);
            if (!Message.IsEmpty())
                FSlateNotificationManager::Get().AddNotification(FNotificationInfo(Message));
        }), FCanExecuteAction::CreateLambda([Editor, Blueprint, bAvailable]()
        {
            return bAvailable && CanEdit(Editor, Blueprint);
        })));
}

void OpenVehiclePreview(const FToolMenuContext& MenuContext)
{
    const UBlueprintEditorToolMenuContext* Context = MenuContext.FindContext<UBlueprintEditorToolMenuContext>();
    UBlueprint* Asset = Context ? Context->GetBlueprintObj() : nullptr;
    if (!WyIsVehicleBlueprint(Asset))
        return;

    // Resolve on click so packaging the bridge does not require the project's editor module.
    IConsoleObject* Object = IConsoleManager::Get().FindConsoleObject(TEXT("WYWebEditor.Open"));
    IConsoleCommand* Command = Object ? Object->AsCommand() : nullptr;
    FString Payload;
    auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Payload);
    Writer->WriteObjectStart();
    Writer->WriteValue(TEXT("path"), Asset->GetPathName());
    Writer->WriteObjectEnd();
    if (!Writer->Close() || !Command || !FGlobalTabmanager::Get()->HasTabSpawner(TEXT("WYWebEditor.vehicle-preview")) ||
        !Command->Execute({TEXT("vehicle-preview"), TEXT("preview.open"), Payload}, nullptr, *GLog))
    {
        FSlateNotificationManager::Get().AddNotification(FNotificationInfo(
            LOCTEXT("PreviewUnavailable", "无法打开载具预览器，请检查工程的 WYEditor 和载具预览器页面是否已发布。")));
    }
}

void AddVehiclePreviewEntry(FToolMenuSection& Section)
{
    // Older project builds still extend this menu themselves.
    UToolMenu* Definition = UToolMenus::Get()->FindMenu(WheelMenuName);
    if (Definition && Definition->FindSection(TEXT("WYPreview.vehicle-preview")))
        return;

    const UBlueprintEditorToolMenuContext* Context = Section.FindContext<UBlueprintEditorToolMenuContext>();
    UBlueprint* Blueprint = Context ? Context->GetBlueprintObj() : nullptr;
    if (!WyIsVehicleBlueprint(Blueprint))
        return;

    Section.AddMenuEntry("WYPreview.vehicle-preview.Open", LOCTEXT("OpenVehiclePreview", "打开载具预览器"),
        LOCTEXT("OpenVehiclePreviewTip", "在载具预览器中查看当前车辆。"),
        FSlateIcon(FAppStyle::GetAppStyleSetName(), TEXT("Icons.Visibility")),
        FToolMenuExecuteAction::CreateStatic(&OpenVehiclePreview));
}

void AddVehicleButton(FToolMenuSection& Section, FSlateIcon VehicleToolsIcon)
{
    const UBlueprintEditorToolMenuContext* Context = Section.FindContext<UBlueprintEditorToolMenuContext>();
    if (!Context || !WyIsVehicleBlueprint(Context->GetBlueprintObj()))
        return;

    FToolMenuEntry Entry = FToolMenuEntry::InitComboButton("WyVehicleWheelParts", FUIAction(),
        FNewToolMenuWidget::CreateLambda([](const FToolMenuContext& MenuContext)
        {
            return UToolMenus::Get()->GenerateWidget(WheelMenuName, MenuContext);
        }), LOCTEXT("VehicleTools", "望月载具工具"), LOCTEXT("CreateVehicleParts", "预览当前车辆，或创建轮毂、轮胎、刹车钳和前大灯。"),
        VehicleToolsIcon);
    Entry.ToolBarData.LabelOverride = FText::GetEmpty();
    Section.AddEntry(Entry);
}

void ExtendWheelToolbar(FName ToolbarName, FName AfterSection, const FSlateIcon& VehicleToolsIcon)
{
    UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(ToolbarName);
    Toolbar->AddSection("WyVehicleWheelTools", FText::GetEmpty(), FToolMenuInsert(AfterSection, EToolMenuInsertType::After))
        .AddDynamicEntry("WyWheelPartsContext", FNewToolMenuSectionDelegate::CreateStatic(&AddVehicleButton, VehicleToolsIcon));
}
}

void WyRegisterWheelToolbar(const FSlateIcon& VehicleToolsIcon)
{
    UToolMenu* Menu = UToolMenus::Get()->RegisterMenu(WheelMenuName);
    FToolMenuSection& Section = Menu->AddSection("Parts");
    Section.AddSubMenu("WyCreateHub", LOCTEXT("Hub", "创建 Hub"), FText::GetEmpty(),
        FNewToolMenuDelegate::CreateStatic(&AddWheelPositions, EWyWheelPart::Hub));
    Section.AddSubMenu("WyCreateTire", LOCTEXT("Tire", "创建 Tire"), FText::GetEmpty(),
        FNewToolMenuDelegate::CreateStatic(&AddWheelPositions, EWyWheelPart::Tire));
    Section.AddSubMenu("WyCreateBrake", LOCTEXT("Brake", "创建 Brake"), FText::GetEmpty(),
        FNewToolMenuDelegate::CreateStatic(&AddWheelPositions, EWyWheelPart::Brake));
    Menu->AddSection("Lights").AddDynamicEntry("WyHeadlightsContext", FNewToolMenuSectionDelegate::CreateStatic(&AddHeadlightsEntry));
    Menu->AddSection("Preview").AddDynamicEntry("WyPreviewContext", FNewToolMenuSectionDelegate::CreateStatic(&AddVehiclePreviewEntry));
    ExtendWheelToolbar("AssetEditor.BlueprintEditor.ToolBar.GraphName", "Debugging", VehicleToolsIcon);
    ExtendWheelToolbar("AssetEditor.BlueprintEditor.ToolBar.DefaultsName", "Settings", VehicleToolsIcon);
}

void WyUnregisterWheelMenu()
{
    if (UToolMenus* Menus = UToolMenus::TryGet())
        Menus->RemoveMenu(WheelMenuName);
}

#undef LOCTEXT_NAMESPACE
