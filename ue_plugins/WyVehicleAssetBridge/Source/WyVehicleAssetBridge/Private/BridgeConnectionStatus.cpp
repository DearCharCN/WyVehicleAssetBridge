#include "BridgeConnectionStatus.h"

#include "Framework/Application/SlateApplication.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "WyVehicleBridgeConnections"

namespace
{
const FName StatusBarMenu(TEXT("LevelEditor.StatusBar.ToolBar"));
}

class SWyMaxConnectionButton : public SCompoundWidget
{
public:
    DECLARE_DELEGATE_OneParam(FOnDisconnect, uint64);
    SLATE_BEGIN_ARGS(SWyMaxConnectionButton) {}
        SLATE_EVENT(FOnDisconnect, OnDisconnect)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs)
    {
        OnDisconnect = InArgs._OnDisconnect;
        ChildSlot
        [
            SAssignNew(Button, SComboButton)
            .ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButton"))
            .ContentPadding(FMargin(6.f, 0.f))
            .MenuPlacement(MenuPlacement_AboveAnchor)
            .HasDownArrow(true)
            .ToolTipText(LOCTEXT("Tooltip", "查看已连接的 3ds Max 进程"))
            .ButtonContent()
            [
                SAssignNew(Label, STextBlock)
            ]
            .MenuContent()
            [
                SNew(SBox)
                .MinDesiredWidth(220.f)
                .MaxDesiredHeight(320.f)
                [
                    SNew(SScrollBox)
                    + SScrollBox::Slot()
                    [
                        SAssignNew(Rows, SVerticalBox)
                    ]
                ]
            ]
        ];
    }

    void SetPeers(const TArray<FWyMaxPeerInfo>& Peers)
    {
        FText Status = LOCTEXT("Disconnected", "未连接");
        if (Peers.Num() == 1)
            Status = LOCTEXT("OneConnection", "Max已连接");
        else if (Peers.Num() > 1)
            Status = FText::Format(LOCTEXT("MultipleConnections", "{0} 已连接"), Peers.Num());
        Label->SetText(Status);

        Rows->ClearChildren();
        if (Peers.IsEmpty())
        {
            Rows->AddSlot().AutoHeight().Padding(8.f, 4.f)
            [
                SNew(STextBlock).Text(LOCTEXT("Empty", "没有已连接的 Max 进程"))
            ];
        }
        for (const FWyMaxPeerInfo& Peer : Peers)
        {
            const FString Name = Peer.VehicleName.IsEmpty() ? LOCTEXT("Unnamed", "未命名").ToString() : Peer.VehicleName;
            const FText PeerName = FText::FromString(FString::Printf(TEXT("%s_%u"), *Name, Peer.ProcessId));
            Rows->AddSlot().AutoHeight().Padding(8.f, 3.f)
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 0.f, 10.f, 0.f)
                [
                    SNew(STextBlock).Text(PeerName)
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                [
                    SNew(SButton)
                    .Text(LOCTEXT("Disconnect", "断开连接"))
                    .OnClicked(this, &SWyMaxConnectionButton::DisconnectPeer, Peer.SessionId)
                ]
            ];
        }
    }

    void Shutdown()
    {
        OnDisconnect.Unbind();
        if (FSlateApplication::IsInitialized() && Button->IsOpen())
            Button->SetIsOpen(false);
    }

private:
    FReply DisconnectPeer(uint64 SessionId)
    {
        OnDisconnect.ExecuteIfBound(SessionId);
        return FReply::Handled();
    }

    FOnDisconnect OnDisconnect;
    TSharedPtr<SComboButton> Button;
    TSharedPtr<STextBlock> Label;
    TSharedPtr<SVerticalBox> Rows;
};

void FWyConnectionStatus::Register()
{
    if (Widget || !UToolMenus::IsToolMenuUIEnabled())
        return;
    FToolMenuOwnerScoped Owner(this);
    UToolMenus* Menus = UToolMenus::Get();
    FToolMenuSection& Section = Menus->ExtendMenu(StatusBarMenu)->FindOrAddSection("WyVehicleBridgeConnections");
    Widget = SNew(SWyMaxConnectionButton)
        .OnDisconnect_Lambda([this](uint64 SessionId) { if (Disconnect) Disconnect(SessionId); });
    Widget->SetPeers(Peers);
    Section.AddEntry(FToolMenuEntry::InitWidget("WyVehicleBridgeMaxConnections", Widget.ToSharedRef(), FText::GetEmpty(), true, false));
    Menus->RefreshMenuWidget(StatusBarMenu);
}

void FWyConnectionStatus::SetPeers(const TArray<FWyMaxPeerInfo>& InPeers)
{
    Peers = InPeers;
    if (Widget)
        Widget->SetPeers(Peers);
}

void FWyConnectionStatus::Shutdown()
{
    Disconnect = nullptr;
    Peers.Reset();
    if (!Widget)
        return;
    Widget->Shutdown();
    UToolMenus::UnregisterOwner(this);
    if (UToolMenus* Menus = UToolMenus::TryGet(); Menus && UToolMenus::IsToolMenuUIEnabled())
        Menus->RefreshMenuWidget(StatusBarMenu);
    Widget.Reset();
}

#undef LOCTEXT_NAMESPACE
