#include "WyTrafficSettings.h"

#include "Engine/DataAsset.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Misc/PackageName.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "WyTrafficSettings"

namespace
{
template <typename T>
T* LoadMesh(const FString& Package)
{
    const FString Path = Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Package);
    if (T* Loaded = FindObject<T>(nullptr, *Path))
        return Loaded;
    return FPackageName::DoesPackageExist(Package) ? LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn) : nullptr;
}
}

bool WyTrafficSettings::Apply(const FString& ModelName, const FString& SkeletalMeshPackage,
                              const FString& ProxyMeshPackage, FText& Result)
{
    USkeletalMesh* VehicleMesh = LoadMesh<USkeletalMesh>(SkeletalMeshPackage);
    if (!VehicleMesh)
    {
        Result = FText::Format(LOCTEXT("MissingVehicle", "无法加载车型骨骼网格体 {0}。"), FText::FromString(SkeletalMeshPackage));
        return false;
    }
    UStaticMesh* ProxyMesh = LoadMesh<UStaticMesh>(ProxyMeshPackage);
    if (!ProxyMesh)
    {
        Result = FText::Format(LOCTEXT("MissingProxy", "请先完成第一步，生成整车静态网格体 {0}。"), FText::FromString(ProxyMeshPackage));
        return false;
    }

    // The project's managed data asset exposes these fields through Unreal reflection.
    constexpr const TCHAR* SettingsPath = TEXT("/Game/WorldLogic/Traffic/DA_WYTrafficSettings.DA_WYTrafficSettings");
    auto* Settings = LoadObject<UDataAsset>(nullptr, SettingsPath, nullptr, LOAD_NoWarn);
    if (!Settings)
    {
        Result = FText::Format(LOCTEXT("MissingSettings", "无法加载交通配置资产 {0}。"), FText::FromString(SettingsPath));
        return false;
    }
    auto* Vehicles = FindFProperty<FArrayProperty>(Settings->GetClass(), TEXT("Vehicles"));
    const auto* Entry = Vehicles ? CastField<FStructProperty>(Vehicles->Inner) : nullptr;
    const auto* NameField = Entry ? FindFProperty<FStrProperty>(Entry->Struct, TEXT("Name")) : nullptr;
    const auto* VehicleField = Entry ? FindFProperty<FObjectProperty>(Entry->Struct, TEXT("VehicleMesh")) : nullptr;
    const auto* ProxyField = Entry ? FindFProperty<FObjectProperty>(Entry->Struct, TEXT("ProxyMesh")) : nullptr;
    if (!NameField || !VehicleField || VehicleField->PropertyClass != USkeletalMesh::StaticClass() ||
        !ProxyField || ProxyField->PropertyClass != UStaticMesh::StaticClass())
    {
        Result = LOCTEXT("InvalidFields", "DA_WYTrafficSettings 的 Vehicles 字段不符合车型结构，请检查 Name、VehicleMesh 和 ProxyMesh 的类型。");
        return false;
    }

    FScriptArrayHelper Rows(Vehicles, Vehicles->ContainerPtrToValuePtr<void>(Settings));
    int32 Match = INDEX_NONE;
    for (int32 Index = 0; Index < Rows.Num(); ++Index)
    {
        if (!NameField->GetPropertyValue_InContainer(Rows.GetRawPtr(Index)).Equals(ModelName, ESearchCase::IgnoreCase))
            continue;
        if (Match != INDEX_NONE)
        {
            Result = FText::Format(LOCTEXT("Duplicate", "Vehicles 中有多个名为 {0} 的元素，请先处理重名。"), FText::FromString(ModelName));
            return false;
        }
        Match = Index;
    }
    const bool bCreate = Match == INDEX_NONE;
    if (!bCreate)
    {
        const void* Row = Rows.GetRawPtr(Match);
        if (NameField->GetPropertyValue_InContainer(Row).Equals(ModelName, ESearchCase::CaseSensitive) &&
            VehicleField->GetObjectPropertyValue_InContainer(Row) == VehicleMesh &&
            ProxyField->GetObjectPropertyValue_InContainer(Row) == ProxyMesh)
        {
            Result = FText::Format(LOCTEXT("Current", "{0} 的交通配置已是最新。"), FText::FromString(ModelName));
            return true;
        }
    }

    const FScopedTransaction Transaction(LOCTEXT("Transaction", "配置交通车型网格体"));
    Settings->SetFlags(RF_Transactional);
    Settings->Modify();
    Settings->PreEditChange(Vehicles);
    if (bCreate)
        Match = Rows.AddValue();
    void* Row = Rows.GetRawPtr(Match);
    NameField->SetPropertyValue_InContainer(Row, ModelName);
    VehicleField->SetObjectPropertyValue_InContainer(Row, VehicleMesh);
    ProxyField->SetObjectPropertyValue_InContainer(Row, ProxyMesh);
    FPropertyChangedEvent Changed(Vehicles, bCreate ? EPropertyChangeType::ArrayAdd : EPropertyChangeType::ValueSet);
    Settings->PostEditChangeProperty(Changed);
    Settings->MarkPackageDirty();

    Result = FText::Format(bCreate ? LOCTEXT("Added", "已在交通配置中添加 {0}。") : LOCTEXT("Updated", "已更新 {0} 的交通配置。"),
                           FText::FromString(ModelName));
    return true;
}

#undef LOCTEXT_NAMESPACE
