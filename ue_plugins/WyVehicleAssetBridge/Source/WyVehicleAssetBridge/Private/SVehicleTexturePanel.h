#pragma once

#include "BridgeTrafficAssembly.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/SListView.h"

struct FWyVehicleTextureRow;

class SWyVehicleTexturePanel : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SWyVehicleTexturePanel) {}
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);
    virtual void Tick(const FGeometry& AllottedGeometry, double CurrentTime, float DeltaTime) override;

private:
    using FRowPtr = TSharedPtr<FWyVehicleTextureRow>;

    enum class EPage { Textures, Traffic, Batch };
    TSharedRef<SWidget> BuildTexturePage();
    TSharedRef<SWidget> BuildBatchPage();
    FReply ReplaceVehicleMeshes();
    enum class ETrafficStep { Proxy, Settings };
    TSharedRef<SWidget> BuildTrafficPage();
    FReply RunTrafficStep(ETrafficStep Step);
    void RefreshTrafficProxyButton();
    TSharedRef<ITableRow> GenerateRow(FRowPtr Item, const TSharedRef<STableViewBase>& OwnerTable);
    TSharedPtr<SWidget> OpenContextMenu();
    FReply Refresh();
    FReply ApplyRow(FRowPtr Row);
    void ApplyRows(TArray<FRowPtr> SelectedRows);
    void UpdateFromBrowser(bool bForceRefresh);

    TArray<FRowPtr> Rows;
    TSharedPtr<SListView<FRowPtr>> List;
    FName BrowserFolder;
    FString VehicleRoot;
    FText ApplyError;
    FWyTrafficPaths TrafficPaths;
    FText TrafficResult;
    FText ProxyButtonText;
    EPage Page = EPage::Textures;
    FText BatchSummary;
    FText BatchDetails;
    bool bBatchError = false;
    bool bTrafficError = false;
    double NextFolderCheckTime = 0.0;
};
