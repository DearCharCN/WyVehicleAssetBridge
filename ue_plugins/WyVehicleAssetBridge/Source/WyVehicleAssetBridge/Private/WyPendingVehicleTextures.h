#pragma once

#include "Engine/AssetUserData.h"
#include "UObject/SoftObjectPath.h"
#include "WyPendingVehicleTextures.generated.h"

// Legacy reader for material instances created by older bridge versions.
// Do not attach this object to materials. Texture assignment derives paths from asset names.
UCLASS(DisplayName = "望月载具材质贴图路径")
class UWyPendingVehicleTextures final : public UAssetUserData
{
    GENERATED_BODY()

  public:
    UPROPERTY(VisibleAnywhere, Category = "WyVehicle", meta = (DisplayName = "创建时缺失的贴图"))
    TMap<FName, FSoftObjectPath> PendingTextures;

    virtual bool IsEditorOnly() const override { return true; }
};
