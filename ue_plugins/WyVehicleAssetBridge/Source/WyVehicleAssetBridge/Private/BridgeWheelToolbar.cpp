#include "BridgeWheelToolbar.h"
#include "BridgeVehicleBlueprint.h"
#include "BridgeWheelBindings.h"
#include "BlueprintEditor.h"
#include "BlueprintEditorContext.h"
#include "Engine/Blueprint.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Styling/AppStyle.h"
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

void AddWheelButton(FToolMenuSection& Section)
{
    const UBlueprintEditorToolMenuContext* Context = Section.FindContext<UBlueprintEditorToolMenuContext>();
    if (!Context || !WyIsVehicleBlueprint(Context->GetBlueprintObj()))
        return;

    FToolMenuEntry Entry = FToolMenuEntry::InitComboButton("WyVehicleWheelParts", FUIAction(),
        FNewToolMenuWidget::CreateLambda([](const FToolMenuContext& MenuContext)
        {
            return UToolMenus::Get()->GenerateWidget(WheelMenuName, MenuContext);
        }), LOCTEXT("WheelParts", "车轮部件"), LOCTEXT("CreateParts", "为当前车辆创建轮毂、轮胎或刹车钳组件。"),
        FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.StaticMeshComponent"));
    Entry.ToolBarData.LabelOverride = FText::GetEmpty();
    Section.AddEntry(Entry);
}

void ExtendWheelToolbar(FName ToolbarName, FName AfterSection)
{
    UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(ToolbarName);
    Toolbar->AddSection("WyVehicleWheelTools", FText::GetEmpty(), FToolMenuInsert(AfterSection, EToolMenuInsertType::After))
        .AddDynamicEntry("WyWheelPartsContext", FNewToolMenuSectionDelegate::CreateStatic(&AddWheelButton));
}
}

void WyRegisterWheelToolbar()
{
    FToolMenuSection& Section = UToolMenus::Get()->RegisterMenu(WheelMenuName)->AddSection("Parts");
    Section.AddSubMenu("WyCreateHub", LOCTEXT("Hub", "创建 Hub"), FText::GetEmpty(),
        FNewToolMenuDelegate::CreateStatic(&AddWheelPositions, EWyWheelPart::Hub));
    Section.AddSubMenu("WyCreateTire", LOCTEXT("Tire", "创建 Tire"), FText::GetEmpty(),
        FNewToolMenuDelegate::CreateStatic(&AddWheelPositions, EWyWheelPart::Tire));
    Section.AddSubMenu("WyCreateBrake", LOCTEXT("Brake", "创建 Brake"), FText::GetEmpty(),
        FNewToolMenuDelegate::CreateStatic(&AddWheelPositions, EWyWheelPart::Brake));
    ExtendWheelToolbar("AssetEditor.BlueprintEditor.ToolBar.GraphName", "Debugging");
    ExtendWheelToolbar("AssetEditor.BlueprintEditor.ToolBar.DefaultsName", "Settings");
}

void WyUnregisterWheelMenu()
{
    if (UToolMenus* Menus = UToolMenus::TryGet())
        Menus->RemoveMenu(WheelMenuName);
}

#undef LOCTEXT_NAMESPACE
