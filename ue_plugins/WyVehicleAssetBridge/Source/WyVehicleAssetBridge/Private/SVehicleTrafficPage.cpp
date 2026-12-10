#include "SVehicleTexturePanel.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "BridgeTrafficBake.h"
#include "Engine/StaticMesh.h"
#include "Misc/PackageName.h"
#include "Misc/ScopedSlowTask.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "WyTrafficSettings.h"

#define LOCTEXT_NAMESPACE "WyVehicleTrafficPage"

namespace
{
bool TrafficMeshExists(const FString& Package)
{
    if (Package.IsEmpty())
        return false;
    const FSoftObjectPath Path(Package + TEXT(".") + FPackageName::GetShortName(Package));
    const FAssetData Asset = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(Path);
    return Asset.IsValid() && Asset.IsInstanceOf<UStaticMesh>();
}
}

TSharedRef<SWidget> SWyVehicleTexturePanel::BuildTrafficPage()
{
    TSharedRef<SGridPanel> Table = SNew(SGridPanel).FillColumn(1, .56f).FillColumn(2, .44f);
    auto AddHeading = [&Table](int32 Column, FText Label)
    {
        Table->AddSlot(Column, 0)
        [
            SNew(SBorder).BorderImage(FAppStyle::GetBrush("Brushes.Header")).Padding(FMargin(10, 6))
            [
                SNew(STextBlock).Text(Label).TextStyle(FAppStyle::Get(), "SmallButtonText")
            ]
        ];
    };
    AddHeading(0, LOCTEXT("Step", "步骤"));
    AddHeading(1, LOCTEXT("Description", "描述"));
    AddHeading(2, LOCTEXT("Asset", "目标资产"));
    AddHeading(3, LOCTEXT("Action", "操作"));

    auto AddStep = [this, &Table](ETrafficStep Step, int32 Row, FText Label, FText Description,
                                  TAttribute<FText> Asset, TAttribute<FText> Button)
    {
        Table->AddSlot(0, Row).Padding(10, 6).VAlign(VAlign_Center)
        [ SNew(STextBlock).Text(Label) ];
        Table->AddSlot(1, Row).Padding(10, 6).VAlign(VAlign_Center)
        [ SNew(STextBlock).Text(Description).AutoWrapText(true) ];
        Table->AddSlot(2, Row).Padding(10, 6).VAlign(VAlign_Center)
        [ SNew(STextBlock).Text(Asset).ToolTipText(Asset).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ];
        Table->AddSlot(3, Row).Padding(10, 6).VAlign(VAlign_Center)
        [
            SNew(SButton).Text(Button).HAlign(HAlign_Center)
            .IsEnabled_Lambda([this] { return !TrafficPaths.VehicleName.IsEmpty(); })
            .OnClicked(this, &SWyVehicleTexturePanel::RunTrafficStep, Step)
        ];
    };
    AddStep(ETrafficStep::Proxy, 1, LOCTEXT("BakeBody", "1. 烘焙整车静态网格"),
        LOCTEXT("ProxyDescription", "按蓝图装配位置合并车身和四个车轮。各部件优先取 LOD3，缺少时依次取 LOD2、LOD1、LOD0。"),
        TAttribute<FText>::CreateLambda([this] { return FText::FromString(FPackageName::GetShortName(TrafficPaths.ProxyPackage)); }),
        TAttribute<FText>::CreateLambda([this] { return ProxyButtonText; }));
    AddStep(ETrafficStep::Wheels, 2, LOCTEXT("BakeWheels", "2. 合并前后轮网格"),
        LOCTEXT("WheelsDescription", "分别以右前轮、右后轮的轮心为轴心，逐层合并轮毂、轮胎和刹车。部件层数不足时复用最后一层 LOD。"),
        TAttribute<FText>::CreateLambda([this] {
            if (TrafficPaths.VehicleName.IsEmpty())
                return FText::GetEmpty();
            return FText::FromString(FPackageName::GetShortName(TrafficPaths.FrontWheelPackage) + TEXT("\n") +
                FPackageName::GetShortName(TrafficPaths.RearWheelPackage));
        }), TAttribute<FText>::CreateLambda([this] { return WheelsButtonText; }));
    AddStep(ETrafficStep::Settings, 3, LOCTEXT("Configure", "3. 配置交通车辆"),
        LOCTEXT("SettingsDescription", "在 Vehicles 中按车型名新增或更新条目，将 VehicleMesh 设为车身骨骼网格，ProxyMesh 设为第一步的整车网格。"),
        FText::FromString(TEXT("DA_WYTrafficSettings / Vehicles")), LOCTEXT("Apply", "写入配表"));

    return SNew(SBox).Padding(8)
    [
        SNew(SVerticalBox)
        + SVerticalBox::Slot().AutoHeight().Padding(0, 2, 0, 10)
        [
            SNew(STextBlock).Text_Lambda([this] {
                return VehicleRoot.IsEmpty() ? LOCTEXT("PickVehicle", "请在内容浏览器中打开一个载具变体文件夹。")
                    : FText::FromString(VehicleRoot);
            })
        ]
        + SVerticalBox::Slot().AutoHeight()[ Table ]
        + SVerticalBox::Slot().AutoHeight().Padding(0, 8)
        [
            SNew(STextBlock).Text_Lambda([this] { return TrafficResult; }).AutoWrapText(true)
            .ColorAndOpacity_Lambda([this] { return bTrafficError ? FSlateColor(EStyleColor::Error) : FSlateColor::UseForeground(); })
        ]
    ];
}

void SWyVehicleTexturePanel::RefreshTrafficButtons()
{
    ProxyButtonText = TrafficMeshExists(TrafficPaths.ProxyPackage) ? LOCTEXT("UpdateProxy", "更新网格体") : LOCTEXT("CreateProxy", "创建网格体");
    const bool bFront = TrafficMeshExists(TrafficPaths.FrontWheelPackage);
    const bool bRear = TrafficMeshExists(TrafficPaths.RearWheelPackage);
    if (bFront && bRear)
        WheelsButtonText = LOCTEXT("UpdateWheels", "更新前后轮");
    else if (bFront || bRear)
        WheelsButtonText = LOCTEXT("SyncWheels", "补齐并更新前后轮");
    else
        WheelsButtonText = LOCTEXT("CreateWheels", "创建前后轮");
}

FReply SWyVehicleTexturePanel::RunTrafficStep(ETrafficStep Step)
{
    const FString DisplayedRoot = VehicleRoot;
    UpdateFromBrowser(false);
    if (VehicleRoot != DisplayedRoot || !WyGetTrafficPaths(VehicleRoot, TrafficPaths))
        return FReply::Handled();

    FScopedSlowTask Progress(0.f, LOCTEXT("Working", "正在处理交通资产"));
    Progress.MakeDialogDelayed(.35f);
    TrafficResult = FText::GetEmpty();
    switch (Step)
    {
    case ETrafficStep::Proxy:
        bTrafficError = !WyBakeTrafficProxy(TrafficPaths, TrafficResult);
        if (!bTrafficError)
            TrafficResult = FText::Format(LOCTEXT("ProxyReady", "已烘焙 {0}。"), FText::FromString(FPackageName::GetShortName(TrafficPaths.ProxyPackage)));
        break;
    case ETrafficStep::Wheels:
        bTrafficError = !WyBakeTrafficWheels(TrafficPaths, TrafficResult);
        if (!bTrafficError)
            TrafficResult = LOCTEXT("WheelsReady", "已生成前轮和后轮静态网格。");
        break;
    case ETrafficStep::Settings:
        bTrafficError = !WyTrafficSettings::Apply(TrafficPaths.VehicleName, TrafficPaths.BodyPackage, TrafficPaths.ProxyPackage, TrafficResult);
        break;
    }
    RefreshTrafficButtons();
    return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
