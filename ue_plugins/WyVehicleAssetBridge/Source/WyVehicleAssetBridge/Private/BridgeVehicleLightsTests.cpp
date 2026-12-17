// Copyright Guangzhou Shiyue Game Technology Co., Ltd. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "BridgeVehicleLights.h"
#include "BridgeVehicleBlueprint.h"
#include "Components/MaterialBillboardComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWyVehicleHeadlightsTest, "WyVehicleAssetBridge.Headlights.SportsCar106",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FWyVehicleHeadlightsTest::RunTest(const FString& Parameters)
{
    UBlueprint* Reference = LoadObject<UBlueprint>(nullptr,
        TEXT("/Game/Vehicle/SportsCar/SportsCar106/SportsCar106_Base/Blueprint/BP_SportsCar106.BP_SportsCar106"));
    auto GetBody = [](UBlueprint* BP) -> USkeletalMeshComponent*
    {
        if (!BP || !BP->GeneratedClass || !BP->SimpleConstructionScript)
            return nullptr;
        return Cast<USkeletalMeshComponent>(BP->GeneratedClass->GetDefaultObject()->GetDefaultSubobjectByName(TEXT("Mesh Component")));
    };
    USkeletalMeshComponent* Source = GetBody(Reference);
    USkeletalMesh* Mesh = Source ? Source->GetSkeletalMeshAsset() : nullptr;
    // Never enter socket creation or interactive placement on the shared reference mesh.
    if (!TestNotNull(TEXT("望月车辆父类"), WyVehicleParentClass()) ||
        !TestTrue(TEXT("106 已有左右大灯插槽"), Mesh && Mesh->FindSocket(TEXT("fx_HeadL")) && Mesh->FindSocket(TEXT("fx_HeadR"))))
        return false;

    FScopedTransaction TestTransaction(INVTEXT("前大灯自动化测试"));
    ON_SCOPE_EXIT { TestTransaction.Cancel(); };
    UPackage* Package = GetTransientPackage();
    const FName Name = MakeUniqueObjectName(Package, UBlueprint::StaticClass(), TEXT("BP_WyHeadlightTest"));
    UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(WyVehicleParentClass(), Package, Name, BPTYPE_Normal);
    USkeletalMeshComponent* Body = GetBody(BP);
    if (!TestTrue(TEXT("临时车辆有独立车身组件"), Body && Body != Source))
        return false;
    BP->ClearFlags(RF_Standalone);
    Body->SetSkeletalMeshAsset(Mesh);
    const int32 Before = BP->SimpleConstructionScript->GetAllNodes().Num();
    FText Message;
    if (!WyCreateHeadlights(BP, Message))
    {
        AddError(Message.ToString());
        return false;
    }
    FKismetEditorUtilities::CompileBlueprint(BP, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
    USimpleConstructionScript* SCS = BP->SimpleConstructionScript;
    if (!TestTrue(TEXT("临时车辆编译通过"), GetBody(BP) && BP->Status != BS_Error))
        return false;

    for (const TCHAR* Side : {TEXT("L"), TEXT("R")})
    {
        const FString LightName = FString(TEXT("HeadLight_")) + Side;
        const FString FlareName = FString(TEXT("Flare_")) + Side;
        auto CheckNode = [&](const FString& Label, UClass* Type, std::initializer_list<const TCHAR*> Fields) -> USCS_Node*
        {
            USCS_Node* Node = SCS->FindSCSNode(*Label);
            USCS_Node* Original = Reference->SimpleConstructionScript->FindSCSNode(*Label);
            auto* Actual = Node ? Cast<USceneComponent>(Node->ComponentTemplate) : nullptr;
            auto* Expected = Original ? Cast<USceneComponent>(Original->ComponentTemplate) : nullptr;
            if (!TestTrue(Label, Actual && Actual->IsA(Type) && Expected && Expected->IsA(Type)))
                return nullptr;
            TestEqual(Label + TEXT(" 相对变换"), Actual->GetRelativeTransform(), Expected->GetRelativeTransform());
            for (const TCHAR* Field : Fields)
            {
                const FProperty* Property = Type->FindPropertyByName(Field);
                TestTrue(Label + TEXT(".") + Field, Property && Property->Identical_InContainer(Actual, Expected));
            }
            return Node;
        };
        USCS_Node* Light = CheckNode(LightName, USpotLightComponent::StaticClass(),
            {TEXT("Mobility"), TEXT("ComponentTags"), TEXT("Intensity"), TEXT("IntensityUnits"), TEXT("LightColor"),
             TEXT("AttenuationRadius"), TEXT("SpecularScale"), TEXT("InnerConeAngle"), TEXT("OuterConeAngle"),
             TEXT("VolumetricScatteringIntensity"), TEXT("IESTexture"), TEXT("bUseIESBrightness"), TEXT("IESBrightnessScale")});
        USCS_Node* Flare = CheckNode(FlareName, UMaterialBillboardComponent::StaticClass(), {TEXT("Mobility"), TEXT("Elements")});
        if (!Light || !Flare)
            return false;
        TestTrue(LightName + TEXT(" 挂接车身"), Light->GetParentComponentTemplate(BP) == GetBody(BP));
        TestEqual(LightName + TEXT(" 插槽"), Light->AttachToName, FName(*(FString(TEXT("fx_Head")) + Side)));
        TestTrue(FlareName + TEXT(" 挂接对应前灯"), SCS->FindParentNode(Flare) == Light && Flare->AttachToName.IsNone());
    }

    TestFalse(TEXT("完整配置禁用菜单"), WyCanCreateHeadlights(BP, Message));
    TestFalse(TEXT("重复执行无改动"), WyCreateHeadlights(BP, Message));
    TestEqual(TEXT("只新增两盏灯和两个光晕"), SCS->GetAllNodes().Num(), Before + 4);
    if (HasAnyErrors())
        return false;

    // Simulate an existing car with a tuned light and one missing flare.
    auto* Tuned = CastChecked<USpotLightComponent>(SCS->FindSCSNode(TEXT("HeadLight_R"))->ComponentTemplate);
    Tuned->SetIntensity(67.f);
    SCS->RemoveNode(SCS->FindSCSNode(TEXT("Flare_R")));
    FKismetEditorUtilities::CompileBlueprint(BP, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
    if (!WyCanCreateHeadlights(BP, Message) || !WyCreateHeadlights(BP, Message))
    {
        AddError(Message.ToString());
        return false;
    }
    USCS_Node* Right = SCS->FindSCSNode(TEXT("HeadLight_R"));
    USCS_Node* Restored = SCS->FindSCSNode(TEXT("Flare_R"));
    TestTrue(TEXT("仅补齐缺少的右侧光晕"), Right && Restored && SCS->FindParentNode(Restored) == Right &&
        SCS->GetAllNodes().Num() == Before + 4);
    TestTrue(TEXT("保留手调光强"), Right && CastChecked<USpotLightComponent>(Right->ComponentTemplate)->Intensity == 67.f);
    TestFalse(TEXT("补齐后禁用菜单"), WyCanCreateHeadlights(BP, Message));
    return !HasAnyErrors();
}

#endif
