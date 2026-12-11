#include "BridgeTrafficAssembly.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "BridgeAssets.h"
#include "BridgeVehicleBlueprint.h"
#include "BridgeWheelBindings.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Misc/PackageName.h"

bool WyGetTrafficPaths(const FString& Folder, FWyTrafficPaths& Out)
{
    Out = {};
    const FString Root = WyVehicleRootForFolder(Folder);
    if (Root.IsEmpty())
        return false;
    const FString VariantFolder = FPackageName::GetShortName(Root);
    const FString Model = FPackageName::GetShortName(FPackageName::GetLongPackagePath(Root));
    Out.VehicleName = VariantFolder.Equals(Model + TEXT("_Base"), ESearchCase::CaseSensitive) ? Model : VariantFolder;
    Out.BlueprintPackage = Root / TEXT("Blueprint") / (TEXT("BP_") + Out.VehicleName);
    const FString BodyPrefix = Root / TEXT("SkeletalMesh") / TEXT("SK_");
    Out.BodyPackage = BodyPrefix + Out.VehicleName;
    if (Out.VehicleName != Model)
    {
        // Earlier bridge assets use the bare model name even inside a variant's own folder.
        const auto PackageHasAsset = [](const FString& Package)
        {
            const FSoftObjectPath Path(Package + TEXT(".") + FPackageName::GetShortName(Package));
            return FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(Path).IsValid() || FPackageName::DoesPackageExist(Package);
        };
        const FString ExistingName = BodyPrefix + Model;
        if (!PackageHasAsset(Out.BodyPackage) && PackageHasAsset(ExistingName))
            Out.BodyPackage = ExistingName;
    }
    const FString Prefix = Root / TEXT("StaticMesh") / (TEXT("SM_") + Out.VehicleName);
    Out.ProxyPackage = Prefix + TEXT("_Traffic_LOD3");
    Out.FrontWheelPackage = Prefix + TEXT("_WheelF_Traffic");
    Out.RearWheelPackage = Prefix + TEXT("_WheelR_Traffic");
    return true;
}

namespace
{
struct FMount
{
    USceneComponent* Parent;
    FName Socket;
    FName Name;
};

using FMounts = TMap<USceneComponent*, FMount>;
constexpr int32 WheelCount = UE_ARRAY_COUNT(WyVehicleWheels);
constexpr EWyWheelPart Roles[] = { EWyWheelPart::Hub, EWyWheelPart::Tire, EWyWheelPart::Brake };

struct FAssembly
{
    FWyTrafficMeshPart Body;
    TOptional<FWyTrafficMeshPart> Wheels[WheelCount][UE_ARRAY_COUNT(Roles)];
};

FMounts ReadMounts(UBlueprintGeneratedClass* Class, const AActor* CDO)
{
    FMounts Mounts;
    for (UActorComponent* Component : CDO->GetComponents())
        if (USceneComponent* Scene = Cast<USceneComponent>(Component))
            Mounts.Add(Scene, { Scene->GetAttachParent(), Scene->GetAttachSocketName(), Scene->GetFName() });

    TArray<UBlueprintGeneratedClass*> Hierarchy;
    UBlueprint::GetBlueprintHierarchyFromClass(Class, Hierarchy);
    for (const UBlueprintGeneratedClass* Level : Hierarchy)
    {
        USimpleConstructionScript* SCS = Level->SimpleConstructionScript;
        if (!SCS)
            continue;
        for (USCS_Node* Node : SCS->GetAllNodes())
        {
            USceneComponent* Scene = Node ? Cast<USceneComponent>(Node->GetActualComponentTemplate(Class)) : nullptr;
            if (!Scene)
                continue;
            const USCS_Node* LocalParent = SCS->FindParentNode(Node);
            USceneComponent* Parent = LocalParent ? Cast<USceneComponent>(LocalParent->GetActualComponentTemplate(Class))
                                                  : Node->GetParentComponentTemplate(Class);
            Mounts.Add(Scene, { Parent ? Parent : CDO->GetRootComponent(), Node->AttachToName, Node->GetVariableName() });
        }
    }
    return Mounts;
}

TOptional<EWyWheelPart> WheelRole(const FString& PartName)
{
    const FString Base = WyVehiclePartBase(WyStaticMeshPartName(PartName));
    if (Base == TEXT("Hub")) return EWyWheelPart::Hub;
    if (Base == TEXT("Tire")) return EWyWheelPart::Tire;
    if (Base == TEXT("BrakeF") || Base == TEXT("BrakeR") || Base == TEXT("BrakeB")) return EWyWheelPart::Brake;
    return {};
}

// Walk the authored component tree instead of spawning a vehicle and executing its construction script.
// Geometry and wheel centers use the body mesh's reference frame, matching the traffic runtime.
bool ResolveMount(const FMounts& Mounts, USceneComponent* Visual, USkeletalMeshComponent* Body,
                  FTransform& Transform, FName& BodyBone)
{
    TArray<USceneComponent*, TInlineAllocator<8>> Chain;
    for (USceneComponent* Scene = Visual; Scene != Body; )
    {
        const FMount* Mount = Mounts.Find(Scene);
        if (!Mount || !Mount->Parent || Chain.Contains(Scene))
            return false;
        Chain.Add(Scene);
        Scene = Mount->Parent;
    }

    Transform = FTransform::Identity;
    for (int32 Index = Chain.Num() - 1; Index >= 0; --Index)
    {
        USceneComponent* Child = Chain[Index];
        const FMount& Mount = Mounts.FindChecked(Child);
        FTransform Socket = FTransform::Identity;
        if (!Mount.Socket.IsNone() && Mount.Parent == Body)
        {
            USkeletalMesh* Mesh = Body->GetSkeletalMeshAsset();
            const USkeletalMeshSocket* Attachment = Mesh->FindSocket(Mount.Socket);
            BodyBone = Attachment ? Attachment->BoneName : Mount.Socket;
            const int32 BoneIndex = Mesh->GetRefSkeleton().FindBoneIndex(BodyBone);
            if (BoneIndex == INDEX_NONE)
                return false;
            Socket = Mesh->GetRefSkeleton().GetBoneAbsoluteTransform(BoneIndex);
            if (Attachment)
                Socket = Attachment->GetSocketLocalTransform() * Socket;
        }
        else if (!Mount.Socket.IsNone())
        {
            Socket = Mount.Parent->GetSocketTransform(Mount.Socket, RTS_Component);
        }
        const FTransform Local = Child->GetRelativeTransform();
        Transform = Local * (Socket * Transform);
        if (Child->IsUsingAbsoluteLocation()) Transform.SetLocation(Local.GetLocation());
        if (Child->IsUsingAbsoluteRotation()) Transform.SetRotation(Local.GetRotation());
        if (Child->IsUsingAbsoluteScale()) Transform.SetScale3D(Local.GetScale3D());
    }
    return true;
}

bool ReadAssembly(const FWyTrafficPaths& Paths, bool bRightOnly, FAssembly& Out, FText& Error)
{
    const FString ObjectPath = Paths.BlueprintPackage + TEXT(".") + FPackageName::GetShortName(Paths.BlueprintPackage);
    UBlueprint* BP = LoadObject<UBlueprint>(nullptr, *ObjectPath);
    UBlueprintGeneratedClass* Class = BP ? Cast<UBlueprintGeneratedClass>(BP->GeneratedClass) : nullptr;
    if (!Class || BP->Status == BS_Error || !Class->IsChildOf(AActor::StaticClass()))
    {
        Error = FText::FromString(FString::Printf(TEXT("无法读取已编译的车辆蓝图 %s。"), *Paths.BlueprintPackage));
        return false;
    }
    AActor* CDO = Class->GetDefaultObject<AActor>();
    USkeletalMeshComponent* Body = Cast<USkeletalMeshComponent>(CDO->GetDefaultSubobjectByName(TEXT("Mesh Component")));
    if (!Body || !Body->GetSkeletalMeshAsset())
    {
        Error = FText::FromString(FString::Printf(TEXT("%s 的 Mesh Component 缺少车身骨骼网格。"), *BP->GetName()));
        return false;
    }
    Out.Body.SkeletalMesh = Body->GetSkeletalMeshAsset();
    Out.Body.Materials = Body->GetMaterials();
    const FMounts Mounts = ReadMounts(Class, CDO);
    for (const auto& Pair : Mounts)
    {
        UStaticMeshComponent* Visual = Cast<UStaticMeshComponent>(Pair.Key);
        if (!Visual || !Visual->GetStaticMesh() || !Visual->GetVisibleFlag() || Visual->bHiddenInGame)
            continue;

        // A custom mesh can occupy a standard component slot such as Hub_0000_D_WheelFL.
        const FString Variable = Pair.Value.Name.ToString();
        FString SlotName, Suffix;
        Variable.Split(TEXT("_D_Wheel"), &SlotName, &Suffix);
        TOptional<EWyWheelPart> Role = WheelRole(Visual->GetStaticMesh()->GetName());
        if (!Role.IsSet())
            Role = WheelRole(SlotName);
        if (!Role.IsSet())
            continue;

        FWyTrafficMeshPart Part;
        FName Bone;
        if (!ResolveMount(Mounts, Visual, Body, Part.Transform, Bone))
            continue;
        for (int32 Index = 0; Index < WheelCount; ++Index)
        {
            const FWyWheelBinding& Wheel = WyVehicleWheels[Index];
            if (bRightOnly && Wheel.bLeft)
                continue;
            const bool bByBone = Bone == Wheel.WheelBone || Bone == Wheel.BrakeBone;
            if (!bByBone && !Bone.IsNone())
                continue;
            if (!bByBone && !Variable.EndsWith(FString(TEXT("_")) + Wheel.WheelBone))
                continue;
            auto& Slot = Out.Wheels[Index][static_cast<int32>(Role.GetValue())];
            if (Slot.IsSet())
            {
                Error = FText::FromString(FString::Printf(TEXT("%s 的 %s 装有多个 %s 组件，请检查车辆蓝图。"),
                    *BP->GetName(), Wheel.WheelBone, WyWheelMeshNames(Role.GetValue(), Wheel.bFront).Preferred));
                return false;
            }
            Part.StaticMesh = Visual->GetStaticMesh();
            Part.Materials = Visual->GetMaterials();
            Slot = MoveTemp(Part);
            break;
        }
    }
    return true;
}

bool CopyWheel(const FAssembly& Assembly, int32 Index, bool bStandalone, TArray<FWyTrafficMeshPart>& Parts, FText& Error)
{
    const FWyWheelBinding& Wheel = WyVehicleWheels[Index];
    FVector Center = FVector::ZeroVector;
    if (bStandalone)
    {
        const USkeletalMesh* Mesh = Assembly.Body.SkeletalMesh;
        const int32 Bone = Mesh->GetRefSkeleton().FindBoneIndex(Wheel.WheelBone);
        if (Bone == INDEX_NONE)
        {
            Error = FText::FromString(FString::Printf(TEXT("车身骨骼缺少车轮挂点 %s。"), Wheel.WheelBone));
            return false;
        }
        Center = Mesh->GetRefSkeleton().GetBoneAbsoluteTransform(Bone).GetLocation();
    }
    for (EWyWheelPart Role : Roles)
    {
        const auto& Slot = Assembly.Wheels[Index][static_cast<int32>(Role)];
        if (!Slot.IsSet())
        {
            if (bStandalone || Role == EWyWheelPart::Tire)
            {
                Error = FText::FromString(FString::Printf(TEXT("车辆蓝图的 %s 缺少可见且已装配的 %s。"),
                    Wheel.WheelBone, WyWheelMeshNames(Role, Wheel.bFront).Preferred));
                return false;
            }
            continue;
        }
        FWyTrafficMeshPart& Part = Parts.Add_GetRef(Slot.GetValue());
        Part.Transform.AddToTranslation(-Center);
    }
    return true;
}
}

bool WyGatherTrafficProxy(const FWyTrafficPaths& Paths, TArray<FWyTrafficMeshPart>& Parts, FText& Error)
{
    FAssembly Assembly;
    if (!ReadAssembly(Paths, false, Assembly, Error))
        return false;
    TArray<FWyTrafficMeshPart> Result = { MoveTemp(Assembly.Body) };
    for (int32 Index = 0; Index < WheelCount; ++Index)
        if (!CopyWheel(Assembly, Index, false, Result, Error))
            return false;
    Parts = MoveTemp(Result);
    return true;
}

bool WyGatherTrafficWheels(const FWyTrafficPaths& Paths, TArray<FWyTrafficMeshPart>& Front,
                           TArray<FWyTrafficMeshPart>& Rear, FText& Error)
{
    FAssembly Assembly;
    if (!ReadAssembly(Paths, true, Assembly, Error))
        return false;
    TArray<FWyTrafficMeshPart> FrontParts, RearParts;
    for (int32 Index = 0; Index < WheelCount; ++Index)
    {
        const FWyWheelBinding& Wheel = WyVehicleWheels[Index];
        if (!Wheel.bLeft && !CopyWheel(Assembly, Index, true, Wheel.bFront ? FrontParts : RearParts, Error))
            return false;
    }
    Front = MoveTemp(FrontParts);
    Rear = MoveTemp(RearParts);
    return true;
}
