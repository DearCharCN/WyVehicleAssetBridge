#include "BridgeVehicleBlueprint.h"
#include "BridgeAssets.h"
#include "BridgeVehicleLODSync.h"
#include "BridgeWheelBindings.h"

#include "Animation/AnimBlueprint.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/CollisionProfile.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Pawn.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "MeshDescription.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace
{
constexpr const TCHAR* WheelOptions[] = {TEXT("Front Wheel Options"), TEXT("Rear Wheel Options")};

// FGear and the managed vehicle class belong to the destination project. Resolving the
// native defaults by reflection also lets the bridge editor module load in an empty project.
struct FVehicleDefaults
{
    APawn* Pawn = nullptr;
    USkeletalMeshComponent* Mesh = nullptr;
    UClass* OrbitCameraClass = nullptr;
    UObject* FrontAxle = nullptr;
    UObject* RearAxle = nullptr;
    FFloatProperty* MaxSteerAngle = nullptr;
    FBoolProperty* HasHandbrake = nullptr;
    UObject* Wheel[UE_ARRAY_COUNT(WyVehicleWheels)]{};
    UObject* Options[UE_ARRAY_COUNT(WheelOptions)]{};
    FNameProperty* BoneName = nullptr;
    FFloatProperty* Radius = nullptr;
    FFloatProperty* Width = nullptr;

    bool Read(UClass* Class, FString& Error)
    {
        Pawn = Class ? Class->GetDefaultObject<APawn>() : nullptr;
        if (!Pawn)
        {
            Error = TEXT("无法读取车辆类的默认 Pawn。");
            return false;
        }
        const auto Component = [&](const TCHAR* Name, const TCHAR* ClassPath) -> UObject*
        {
            UObject* Object = Pawn->GetDefaultSubobjectByName(FName(Name));
            UClass* ComponentClass = FindObject<UClass>(nullptr, ClassPath);
            if (!Object || !ComponentClass || !Object->IsA(ComponentClass))
            {
                Error = FString::Printf(TEXT("车辆类 %s 缺少 FGear 默认组件 %s。"), *Class->GetName(), Name);
                return nullptr;
            }
            return Object;
        };

        Mesh = Cast<USkeletalMeshComponent>(Component(TEXT("Mesh Component"), TEXT("/Script/FGearPlugin.FGearSkeletalMeshComponent")));
        if (!Mesh)
            return false;
        OrbitCameraClass = FindObject<UClass>(nullptr, TEXT("/Script/FGearPlugin.FGearOrbitCamera"));
        if (!OrbitCameraClass || !OrbitCameraClass->IsChildOf(USceneComponent::StaticClass()) || OrbitCameraClass->HasAnyClassFlags(CLASS_Abstract))
        {
            Error = TEXT("无法创建 FGearOrbitCamera 环绕相机组件。");
            return false;
        }
        FrontAxle = Component(TEXT("Front Axle"), TEXT("/Script/FGearPlugin.FGearAxle"));
        RearAxle = Component(TEXT("Rear Axle"), TEXT("/Script/FGearPlugin.FGearAxle"));
        if (!FrontAxle || !RearAxle)
            return false;
        MaxSteerAngle = FindFProperty<FFloatProperty>(FrontAxle->GetClass(), TEXT("mMaxSteerAngle"));
        HasHandbrake = FindFProperty<FBoolProperty>(FrontAxle->GetClass(), TEXT("mHasHandbrake"));
        if (!MaxSteerAngle || !HasHandbrake)
        {
            Error = TEXT("FGear 车轴缺少最大转向角或手刹属性。");
            return false;
        }
        for (int32 I = 0; I < UE_ARRAY_COUNT(WyVehicleWheels); ++I)
        {
            Wheel[I] = Component(WyVehicleWheels[I].Component, TEXT("/Script/FGearPlugin.FGearWheel"));
            if (!Wheel[I])
                return false;
        }
        for (int32 I = 0; I < UE_ARRAY_COUNT(WheelOptions); ++I)
        {
            Options[I] = Component(WheelOptions[I], TEXT("/Script/FGearPlugin.FGearWheelOptions"));
            if (!Options[I])
                return false;
        }
        BoneName = FindFProperty<FNameProperty>(Wheel[0]->GetClass(), TEXT("mBoneName"));
        Radius = FindFProperty<FFloatProperty>(Options[0]->GetClass(), TEXT("mRadius"));
        Width = FindFProperty<FFloatProperty>(Options[0]->GetClass(), TEXT("mWidth"));
        if (!BoneName || !Radius || !Width)
        {
            Error = TEXT("FGear 车轮组件缺少 Bone Name、Radius 或 Width 属性。");
            return false;
        }
        return true;
    }
};

FName AttachmentBone(EWyWheelPart Part, const FWyWheelBinding& Wheel)
{
    return Part == EWyWheelPart::Brake ? Wheel.BrakeBone : Wheel.WheelBone;
}

FName WheelComponentName(const FString& PartName, const FWyWheelBinding& Wheel)
{
    return FName(*FString::Printf(TEXT("%s_%s"), *PartName, Wheel.WheelBone));
}

USCS_Node* AddWheelComponent(USimpleConstructionScript* SCS, UClass* VisualClass, USkeletalMeshComponent* Body, UStaticMesh* Mesh,
                             EWyWheelPart Part, const FWyWheelBinding& Wheel, FString& Error)
{
    const FName Name = WheelComponentName(WyStaticMeshPartName(Mesh->GetName()), Wheel);
    USCS_Node* Node = SCS->CreateNode(VisualClass, Name);
    UStaticMeshComponent* Visual = Node ? Cast<UStaticMeshComponent>(Node->ComponentTemplate) : nullptr;
    if (!Visual)
    {
        Error = FString::Printf(TEXT("创建车轮可视组件 %s 失败。"), *Name.ToString());
        return nullptr;
    }
    Visual->SetStaticMesh(Mesh);
    Visual->SetMobility(EComponentMobility::Movable);
    Visual->SetRelativeTransform(FTransform::Identity);
    // Keep the left-side mounting turn on the visual part, outside the FGear bone axes.
    if (Wheel.bLeft)
        Visual->SetRelativeRotation(FRotator(0., 180., 0.));
    Visual->SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
    Visual->SetGenerateOverlapEvents(false);
    Node->SetParent(Body);
    Node->AttachToName = AttachmentBone(Part, Wheel);
    SCS->AddNode(Node);
    return Node;
}

bool ConfigureLODSync(UBlueprint* Blueprint, FWyVehicleLODSync& Sync, FString& Error)
{
    if (!Sync.Prepare(Blueprint, false, Error))
        return false;
    if (!Sync.Apply(Blueprint))
    {
        Error = TEXT("无法创建或配置车辆 LODSyncComponent。");
        return false;
    }
    return true;
}

TOptional<EWyWheelPart> WheelPartFromMesh(const UStaticMesh* Mesh)
{
    if (!Mesh)
        return {};
    const FString Name = WyStaticMeshPartName(Mesh->GetName());
    if (Name.Equals(TEXT("BrakeF"), ESearchCase::IgnoreCase) || Name.Equals(TEXT("BrakeR"), ESearchCase::IgnoreCase) ||
        Name.Equals(TEXT("BrakeB"), ESearchCase::IgnoreCase))
        return EWyWheelPart::Brake;
    const FString Base = WyVehiclePartBase(Name);
    if (Base.Len() == Name.Len())
        return {};
    if (WyIsHubBase(Base)) return EWyWheelPart::Hub;
    if (WyIsTireBase(Base)) return EWyWheelPart::Tire;
    return {};
}

bool OccupiesWheelSlot(const UStaticMeshComponent* Visual, FName Name, FName Socket, EWyWheelPart Part, const FWyWheelBinding& Wheel)
{
    if (!Socket.IsNone() && Socket != AttachmentBone(Part, Wheel))
        return false;
    if (const auto MeshPart = WheelPartFromMesh(Visual->GetStaticMesh()))
    {
        if (MeshPart.GetValue() != Part)
            return false;
        if (!Socket.IsNone())
            return true;
    }
    // The standard variable name still identifies an unassigned or custom mesh.
    const auto Names = WyWheelMeshNames(Part, Wheel.bFront);
    return Name == WheelComponentName(Names.Preferred, Wheel) || (Names.Fallback && Name == WheelComponentName(Names.Fallback, Wheel));
}

bool HasWheelComponent(UBlueprintGeneratedClass* Class, const APawn* CDO, const USkeletalMeshComponent* Body,
                       EWyWheelPart Part, const FWyWheelBinding& Wheel)
{
    for (UActorComponent* Component : CDO->GetComponents())
        if (const auto* Visual = Cast<UStaticMeshComponent>(Component))
            if (Visual->GetAttachParent() == Body && OccupiesWheelSlot(Visual, Visual->GetFName(), Visual->GetAttachSocketName(), Part, Wheel))
                return true;

    TArray<UBlueprintGeneratedClass*> Hierarchy;
    UBlueprint::GetBlueprintHierarchyFromClass(Class, Hierarchy);
    for (UBlueprintGeneratedClass* Level : Hierarchy)
    {
        if (!Level->SimpleConstructionScript)
            continue;
        // An SCS node attached to a native component is a root in that SCS.
        // UE attaches it to the actor root when no explicit parent resolves.
        for (USCS_Node* Node : Level->SimpleConstructionScript->GetRootNodes())
        {
            const auto* Visual = Node ? Cast<UStaticMeshComponent>(Node->GetActualComponentTemplate(Class)) : nullptr;
            if (!Visual)
                continue;
            const USceneComponent* Parent = Node->GetParentComponentTemplate(Class);
            if ((Parent ? Parent : CDO->GetRootComponent()) == Body &&
                OccupiesWheelSlot(Visual, Node->GetVariableName(), Node->AttachToName, Part, Wheel))
                return true;
        }
    }
    return false;
}

bool ResolveWheelComponent(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex,
                           UClass*& VisualClass, USkeletalMeshComponent*& Body, UStaticMesh*& Mesh, FText& Reason)
{
    auto* Class = Blueprint ? Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass) : nullptr;
    if (!Class || !WyIsVehicleBlueprint(Blueprint) ||
        !Blueprint->SimpleConstructionScript || WheelIndex < 0 || WheelIndex >= UE_ARRAY_COUNT(WyVehicleWheels))
    {
        Reason = INVTEXT("请选择可编辑的望月车辆蓝图和有效轮位。");
        return false;
    }
    FString Error;
    VisualClass = WyResolveSyncedStaticMeshClass(Error);
    if (!VisualClass)
    {
        Reason = FText::FromString(Error);
        return false;
    }
    auto* CDO = Class->GetDefaultObject<APawn>();
    Body = CDO ? Cast<USkeletalMeshComponent>(CDO->GetDefaultSubobjectByName(TEXT("Mesh Component"))) : nullptr;
    const FWyWheelBinding& Wheel = WyVehicleWheels[WheelIndex];
    if (Body && HasWheelComponent(Class, CDO, Body, Part, Wheel))
    {
        Reason = INVTEXT("该轮位已有此组件。");
        return false;
    }
    const USkeletalMesh* BodyMesh = Body ? Body->GetSkeletalMeshAsset() : nullptr;
    const FName Bone = AttachmentBone(Part, Wheel);
    if (!BodyMesh || BodyMesh->GetRefSkeleton().FindBoneIndex(Bone) == INDEX_NONE)
    {
        Reason = FText::Format(INVTEXT("车身骨骼网格缺少挂点 {0}。"), FText::FromName(Bone));
        return false;
    }
    Mesh = WyFindWheelPartAsset(Blueprint, BodyMesh, Part, WheelIndex, Reason);
    return Mesh != nullptr;
}

bool MeasureTire(UStaticMesh* Tire, float& RadiusMeters, float& WidthMeters, FString& Error)
{
    const FMeshDescription* Source = Tire ? Tire->GetMeshDescription(0) : nullptr;
    if (!Source || Source->Triangles().Num() == 0)
    {
        Error = FString::Printf(TEXT("%s 缺少 LOD0 源三角网格，无法测量轮胎。"), *GetNameSafe(Tire));
        return false;
    }
    const auto Positions = Source->GetVertexPositions();
    // Wheel rotation axis is vehicle Y. Keep the artist's mounting offset intact
    // while measuring the tread radius in XZ and the full section width along Y.
    FBox Bounds(ForceInit);
    for (const FVertexID Vertex : Source->Vertices().GetElementIDs())
        Bounds += FVector(Positions[Vertex]);
    const FVector Center = Bounds.GetCenter();
    double RadiusSquared = 0.;
    for (const FVertexID Vertex : Source->Vertices().GetElementIDs())
    {
        const FVector Delta = FVector(Positions[Vertex]) - Center;
        RadiusSquared = FMath::Max(RadiusSquared, FMath::Square(Delta.X) + FMath::Square(Delta.Z));
    }
    WidthMeters = static_cast<float>(Bounds.GetSize().Y * .01);
    RadiusMeters = static_cast<float>(FMath::Sqrt(RadiusSquared) * .01);
    if (!FMath::IsFinite(WidthMeters) || !FMath::IsFinite(RadiusMeters) || WidthMeters <= 0 || RadiusMeters <= 0)
    {
        Error = FString::Printf(TEXT("%s 的轮胎半径或宽度无效，请检查 LOD0 的尺寸和轮轴方向（UE 的 Y 轴）。"), *GetNameSafe(Tire));
        return false;
    }
    return true;
}
} // namespace

UClass* WyVehicleParentClass()
{
    return FindObject<UClass>(nullptr, TEXT("/Script/UnrealSharp.WYAutomobileCS_C"));
}

UClass* WyResolveSyncedStaticMeshClass(FString& Error)
{
    // WangYue is a project module, unavailable when packaging this editor plugin in isolation.
    UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/WangYue.SyncedStaticMeshComponent"));
    if (!Class || !Class->IsChildOf(UStaticMeshComponent::StaticClass()) ||
        Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
    {
        Error = TEXT("无法使用 SyncedStaticMeshComponent，请确认当前工程已加载包含该组件的 WangYue 模块。");
        return nullptr;
    }
    return Class;
}

bool WyIsVehicleBlueprint(const UBlueprint* Blueprint)
{
    UClass* Parent = WyVehicleParentClass();
    return Blueprint && Blueprint->ParentClass && Parent && Blueprint->ParentClass->IsChildOf(Parent);
}

bool WyCanAddWheelPart(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex, FText& Reason)
{
    UClass* VisualClass = nullptr;
    USkeletalMeshComponent* Body = nullptr;
    UStaticMesh* Mesh = nullptr;
    return ResolveWheelComponent(Blueprint, Part, WheelIndex, VisualClass, Body, Mesh, Reason);
}

bool WyAddWheelPart(UBlueprint* Blueprint, EWyWheelPart Part, int32 WheelIndex, FText& Reason)
{
    UClass* VisualClass = nullptr;
    USkeletalMeshComponent* Body = nullptr;
    UStaticMesh* Mesh = nullptr;
    if (!ResolveWheelComponent(Blueprint, Part, WheelIndex, VisualClass, Body, Mesh, Reason))
        return false;
    const bool bWasDirty = Blueprint->GetPackage()->IsDirty();
    FScopedTransaction Transaction(INVTEXT("创建载具车轮组件"));
    Blueprint->Modify();
    FString Error;
    USCS_Node* Added = AddWheelComponent(Blueprint->SimpleConstructionScript, VisualClass, Body, Mesh, Part, WyVehicleWheels[WheelIndex], Error);
    FWyVehicleLODSync Sync;
    if (!Added || !ConfigureLODSync(Blueprint, Sync, Error))
    {
        if (Added)
        {
            Blueprint->SimpleConstructionScript->RemoveNode(Added);
            Added->ComponentTemplate->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
        }
        Transaction.Cancel();
        Blueprint->GetPackage()->SetDirtyFlag(bWasDirty);
        Reason = FText::FromString(Error);
        return false;
    }
    FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
    return true;
}

UClass* WyResolveVehicleParent(FString& Error)
{
    UClass* Parent = WyVehicleParentClass();
    UClass* FGearVehicle = FindObject<UClass>(nullptr, TEXT("/Script/FGearPlugin.FGearVehicle"));
    if (!Parent || !FGearVehicle || !Parent->IsChildOf(FGearVehicle) || !FKismetEditorUtilities::CanCreateBlueprintOfClass(Parent))
    {
        Error = TEXT("无法使用望月车辆父类 WYAutomobileCS，请确认当前工程已加载 FGear 和望月 UnrealSharp 脚本。");
        return nullptr;
    }
    FVehicleDefaults Defaults;
    return Defaults.Read(Parent, Error) && WyResolveSyncedStaticMeshClass(Error) ? Parent : nullptr;
}

bool WyCreateVehicleBlueprint(UPackage* Outer, FName Name, UClass* ParentClass, USkeletalMesh* Mesh,
                              UAnimBlueprint* Anim, const FWyAxleMeshes& Front, const FWyAxleMeshes& Rear,
                              UBlueprint*& OutBlueprint, FString& Error)
{
    OutBlueprint = nullptr;
    if (!Outer || !ParentClass || !Mesh || !Front.Hub || !Rear.Hub || !Front.Tire || !Rear.Tire ||
        !Anim || !Anim->GeneratedClass || !Mesh->GetSkeleton() || Anim->TargetSkeleton != Mesh->GetSkeleton())
    {
        Error = TEXT("车辆蓝图需要已生成的车身、轮毂、胎皮和使用同一骨骼的动画蓝图。");
        return false;
    }
    UClass* VisualClass = WyResolveSyncedStaticMeshClass(Error);
    if (!VisualClass)
        return false;
    const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
    for (const FWyWheelBinding& Wheel : WyVehicleWheels)
        for (const TCHAR* Bone : {Wheel.WheelBone, Wheel.BrakeBone})
            if (Skeleton.FindBoneIndex(FName(Bone)) == INDEX_NONE)
            {
                Error = FString::Printf(TEXT("车身骨骼缺少蓝图所需的挂点 %s。"), Bone);
                return false;
            }
    float RadiusMeters[2], WidthMeters[2];
    if (!MeasureTire(Front.Tire, RadiusMeters[0], WidthMeters[0], Error) ||
        !MeasureTire(Rear.Tire, RadiusMeters[1], WidthMeters[1], Error))
        return false;

    OutBlueprint = FKismetEditorUtilities::CreateBlueprint(ParentClass, Outer, Name, BPTYPE_Normal);
    if (!OutBlueprint || !OutBlueprint->SimpleConstructionScript)
    {
        Error = TEXT("UE 未能建立车辆蓝图的组件树。");
        return false;
    }
    OutBlueprint->Modify();
    FVehicleDefaults Defaults;
    if (!Defaults.Read(OutBlueprint->GeneratedClass, Error))
        return false;
    USimpleConstructionScript* SCS = OutBlueprint->SimpleConstructionScript;
    if (!AActor::GetActorClassDefaultComponent(ParentClass, Defaults.OrbitCameraClass))
    {
        USCS_Node* CameraNode = SCS->CreateNode(Defaults.OrbitCameraClass, TEXT("FGearOrbitCamera"));
        if (!CameraNode)
        {
            Error = TEXT("车辆蓝图未能建立 FGearOrbitCamera 环绕相机组件。");
            return false;
        }
        CameraNode->SetParent(Defaults.Mesh);
        SCS->AddNode(CameraNode);
    }
    for (const FWyWheelBinding& Wheel : WyVehicleWheels)
    {
        const auto& Axle = Wheel.bFront ? Front : Rear;
        if (!AddWheelComponent(SCS, VisualClass, Defaults.Mesh, Axle.Hub, EWyWheelPart::Hub, Wheel, Error) ||
            !AddWheelComponent(SCS, VisualClass, Defaults.Mesh, Axle.Tire, EWyWheelPart::Tire, Wheel, Error) ||
            (Axle.Brake && !AddWheelComponent(SCS, VisualClass, Defaults.Mesh, Axle.Brake, EWyWheelPart::Brake, Wheel, Error)))
            return false;
    }

    FWyVehicleLODSync Sync;
    if (!ConfigureLODSync(OutBlueprint, Sync, Error))
        return false;
    FKismetEditorUtilities::CompileBlueprint(OutBlueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
    if (!OutBlueprint->GeneratedClass || OutBlueprint->Status == BS_Error || !Sync.Matches(OutBlueprint))
    {
        Error = FString::Printf(TEXT("车辆蓝图 %s 编译或 LOD 同步配置校验失败，请查看 UE 的蓝图编译日志。"), *Name.ToString());
        return false;
    }
    // Compiling the SCS reinstantiates the generated CDO. Write the inherited
    // native component defaults on the final child CDO, never the parent's CDO.
    if (!Defaults.Read(OutBlueprint->GeneratedClass, Error))
        return false;
    Defaults.Pawn->Modify();
    Defaults.Pawn->AutoPossessAI = EAutoPossessAI::Disabled;
    Defaults.FrontAxle->Modify();
    Defaults.RearAxle->Modify();
    Defaults.MaxSteerAngle->SetPropertyValue_InContainer(Defaults.FrontAxle, 60.f);
    Defaults.HasHandbrake->SetPropertyValue_InContainer(Defaults.FrontAxle, true);
    Defaults.HasHandbrake->SetPropertyValue_InContainer(Defaults.RearAxle, true);
    Defaults.Mesh->Modify();
    Defaults.Mesh->SetSkeletalMesh(Mesh);
    Defaults.Mesh->SetAnimInstanceClass(Anim->GeneratedClass);
    for (int32 I = 0; I < UE_ARRAY_COUNT(WyVehicleWheels); ++I)
    {
        Defaults.Wheel[I]->Modify();
        Defaults.BoneName->SetPropertyValue_InContainer(Defaults.Wheel[I], FName(WyVehicleWheels[I].WheelBone));
    }
    for (int32 I = 0; I < UE_ARRAY_COUNT(Defaults.Options); ++I)
    {
        UObject* Options = Defaults.Options[I];
        Options->Modify();
        Defaults.Radius->SetPropertyValue_InContainer(Options, RadiusMeters[I]);
        Defaults.Width->SetPropertyValue_InContainer(Options, WidthMeters[I]);
    }
    // A freshly spawned pawn only copies inherited native properties listed by the generated class.
    // The last compile built that list before AutoPossessAI was changed on its CDO.
    CastChecked<UBlueprintGeneratedClass>(OutBlueprint->GeneratedClass)->UpdateCustomPropertyListForPostConstruction();
    return true;
}
