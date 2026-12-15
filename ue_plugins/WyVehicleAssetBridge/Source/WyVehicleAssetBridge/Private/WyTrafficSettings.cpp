#include "WyTrafficSettings.h"

#include "BlueprintEditorSettings.h"
#include "BridgeAssets.h"
#include "BridgeTrafficAssembly.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/DataAsset.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "WyTrafficSettings"

namespace
{
template <typename T>
T* LoadAsset(const FString& Package)
{
    const FString Path = Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Package);
    if (T* Loaded = FindObject<T>(nullptr, *Path))
        return Loaded;
    return FPackageName::DoesPackageExist(Package) ? LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn) : nullptr;
}

UBlueprint* ResolveProxyBlueprint(const FString& ModelName, UClass* AllowedClass,
                                  bool& bCreated, bool& bWasDirty, FText& Result)
{
    constexpr const TCHAR* ParentPath = TEXT("/Script/UnrealSharp.WYTrafficProxyCS_C");
    UClass* Parent = FindObject<UClass>(nullptr, ParentPath);
    if (!Parent || !Parent->IsChildOf(AllowedClass))
    {
        Result = FText::Format(LOCTEXT("ProxyParent", "无法将 WYTrafficProxyCS 用作 LowActor，请检查项目脚本及字段要求的父类 {0}。"),
                               FText::FromString(AllowedClass->GetPathName()));
        return nullptr;
    }
    const FString Name = TEXT("BP_Traffic_") + ModelName + TEXT("_Proxy");
    const FString PackageName = TEXT("/Game/WorldLogic/Traffic/Vehicles/") + Name;
    const bool bOnDisk = FPackageName::DoesPackageExist(PackageName);
    UPackage* Package = bOnDisk ? LoadPackage(nullptr, *PackageName, LOAD_None) : FindPackage(nullptr, *PackageName);
    if (Package)
    {
        Package->FullyLoad();
        if (UObject* Existing = FindObjectFast<UObject>(Package, FName(*Name)))
        {
            UBlueprint* BP = Cast<UBlueprint>(Existing);
            if (BP && BP->Status != BS_Error && BP->GeneratedClass && BP->GeneratedClass->IsChildOf(Parent))
                return BP;
            Result = FText::Format(LOCTEXT("WrongProxy", "路径 {0} 已有资产，需要可用的 WYTrafficProxyCS 子蓝图。"),
                                   FText::FromString(PackageName));
            return nullptr;
        }
    }
    const FName GeneratedName(*(Name + TEXT("_C")));
    const bool bOccupied = Package && (Package->FindAssetInPackage() || FindObjectFast<UObject>(Package, GeneratedName));
    if (bOnDisk || bOccupied)
    {
        Result = FText::Format(LOCTEXT("OccupiedProxy", "无法在已有包 {0} 中创建代理蓝图，请检查该路径的资产。"),
                               FText::FromString(PackageName));
        return nullptr;
    }
    if (!FKismetEditorUtilities::CanCreateBlueprintOfClass(Parent))
    {
        Result = LOCTEXT("CannotCreateProxy", "当前工程不允许基于 WYTrafficProxyCS 创建代理蓝图。");
        return nullptr;
    }
    if (!Package)
        Package = CreatePackage(*PackageName);
    bWasDirty = Package->IsDirty();
    // The factory compiles once internally. Keep the completed Blueprint out of the
    // transaction until its generated class is valid, so redo restores it whole.
    TGuardValue<TEnumAsByte<ESaveOnCompile>> NoAutoSave(GetMutableDefault<UBlueprintEditorSettings>()->SaveOnCompile, SoC_Never);
    UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(Parent, Package, FName(*Name), BPTYPE_Normal);
    if (BP)
        FKismetEditorUtilities::CompileBlueprint(BP, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
    if (!BP || BP->Status == BS_Error || !BP->GeneratedClass || !BP->GeneratedClass->IsChildOf(Parent))
    {
        if (BP)
        {
            BP->ClearFlags(RF_Public | RF_Standalone);
            const FName DiscardName = MakeUniqueObjectName(GetTransientPackage(), BP->GetClass(), BP->GetFName());
            BP->Rename(*DiscardName.ToString(), GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
        }
        Package->SetDirtyFlag(bWasDirty);
        Result = FText::Format(LOCTEXT("CompileFailed", "创建或编译 {0} 失败，请查看蓝图编译日志。"), FText::FromString(Name));
        return nullptr;
    }
    bCreated = true;
    return BP;
}
}

bool WyTrafficSettings::Apply(const FWyTrafficPaths& Paths, FText& Result)
{
    const FString& ModelName = Paths.VehicleName;
    UStaticMesh* ProxyMesh = LoadAsset<UStaticMesh>(Paths.ProxyPackage);
    if (!ProxyMesh)
    {
        Result = FText::Format(LOCTEXT("MissingProxy", "请先完成第一步，生成整车静态网格体 {0}。"), FText::FromString(Paths.ProxyPackage));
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
    const auto* HighField = Entry ? FindFProperty<FClassProperty>(Entry->Struct, TEXT("HighActor")) : nullptr;
    const auto* LowField = Entry ? FindFProperty<FClassProperty>(Entry->Struct, TEXT("LowActor")) : nullptr;
    const auto* ProxyField = Entry ? FindFProperty<FObjectProperty>(Entry->Struct, TEXT("ProxyMesh")) : nullptr;
    // Older project schemas also store a skeletal mesh beside the actor classes.
    const FProperty* LegacyMesh = Entry ? Entry->Struct->FindPropertyByName(TEXT("VehicleMesh")) : nullptr;
    const auto* VehicleField = CastField<FObjectProperty>(LegacyMesh);
    if (!NameField || !HighField || !HighField->MetaClass || !LowField || !LowField->MetaClass ||
        !ProxyField || ProxyField->PropertyClass != UStaticMesh::StaticClass() ||
        (LegacyMesh && (!VehicleField || VehicleField->PropertyClass != USkeletalMesh::StaticClass())))
    {
        Result = LOCTEXT("InvalidTrafficFields", "交通配置的 Vehicles 字段类型不匹配，请检查 Name、HighActor、LowActor、ProxyMesh 及旧版 VehicleMesh。");
        return false;
    }
    USkeletalMesh* VehicleMesh = VehicleField ? LoadAsset<USkeletalMesh>(Paths.BodyPackage) : nullptr;
    if (VehicleField && !VehicleMesh)
    {
        Result = FText::Format(LOCTEXT("MissingVehicle", "无法加载车型骨骼网格体 {0}。"), FText::FromString(Paths.BodyPackage));
        return false;
    }
    UBlueprint* HighBP = LoadAsset<UBlueprint>(Paths.BlueprintPackage);
    if (!HighBP || HighBP->Status == BS_Error || !HighBP->GeneratedClass || !HighBP->GeneratedClass->IsChildOf(HighField->MetaClass))
    {
        Result = FText::Format(LOCTEXT("WrongHighActor", "HighActor 需要 {0} 的子类，请检查车辆蓝图 {1} 的父类和编译状态。"),
                               FText::FromString(HighField->MetaClass->GetPathName()), FText::FromString(Paths.BlueprintPackage));
        return false;
    }

    // Check the actual HighActor mesh even when the table has no legacy VehicleMesh field.
    // A component override does not set the skeletal mesh asset's own Physics Asset.
    const auto* Body = Cast<USkeletalMeshComponent>(HighBP->GeneratedClass->GetDefaultSubobjectByName(TEXT("Mesh Component")));
    const USkeletalMesh* BodyMesh = Body ? Body->GetSkeletalMeshAsset() : nullptr;
    if (!BodyMesh)
    {
        Result = FText::Format(LOCTEXT("MissingBodyMesh", "车辆蓝图 {0} 的 Mesh Component 缺少车身骨骼网格体，无法写入配表。"),
                               FText::FromString(HighBP->GetName()));
        return false;
    }
    if (!BodyMesh->GetPhysicsAsset())
    {
        Result = FText::Format(LOCTEXT("MissingBodyPhysics", "车辆蓝图 {0} 使用的骨骼网格体 {1} 未引用物理资产。请在该网格体中设置 Physics Asset 后再写入配表。"),
                               FText::FromString(HighBP->GetName()), FText::FromString(BodyMesh->GetPathName()));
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
    bool bCreatedBP = false;
    bool bWasDirty = false;
    UBlueprint* LowBP = ResolveProxyBlueprint(ModelName, LowField->MetaClass, bCreatedBP, bWasDirty, Result);
    if (!LowBP)
        return false;
    if (!bCreate && !bCreatedBP)
    {
        const void* Row = Rows.GetRawPtr(Match);
        if (NameField->GetPropertyValue_InContainer(Row).Equals(ModelName, ESearchCase::CaseSensitive) &&
            HighField->GetObjectPropertyValue_InContainer(Row) == HighBP->GeneratedClass.Get() &&
            LowField->GetObjectPropertyValue_InContainer(Row) == LowBP->GeneratedClass.Get() &&
            (!VehicleField || VehicleField->GetObjectPropertyValue_InContainer(Row) == VehicleMesh) &&
            ProxyField->GetObjectPropertyValue_InContainer(Row) == ProxyMesh)
        {
            Result = FText::Format(LOCTEXT("Current", "{0} 的交通配置已是最新。"), FText::FromString(ModelName));
            return true;
        }
    }

    const FScopedTransaction Transaction(LOCTEXT("ConfigureActors", "配置交通车型蓝图与网格体"));
    if (bCreatedBP)
        WyRegisterCreatedAsset(LowBP, bWasDirty);
    Settings->SetFlags(RF_Transactional);
    Settings->Modify();
    Settings->PreEditChange(Vehicles);
    if (bCreate)
        Match = Rows.AddValue();
    void* Row = Rows.GetRawPtr(Match);
    NameField->SetPropertyValue_InContainer(Row, ModelName);
    HighField->SetObjectPropertyValue_InContainer(Row, HighBP->GeneratedClass.Get());
    LowField->SetObjectPropertyValue_InContainer(Row, LowBP->GeneratedClass.Get());
    if (VehicleField)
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
